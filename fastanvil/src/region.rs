use std::convert::TryFrom;
use std::io::{self, Cursor, Read, Seek, SeekFrom, Write};
use std::panic::{catch_unwind, AssertUnwindSafe};

use byteorder::{BigEndian, ReadBytesExt, WriteBytesExt};
use flate2::read::ZlibEncoder;
use flate2::Compression;
use num_enum::TryFromPrimitive;

use crate::{Error, Result};

/// the size in bytes of a 'sector' in a region file. Sectors are Minecraft's size unit
/// for chunks. For example, a chunk might be `3 * SECTOR_SIZE` bytes. The
/// actual compressed bytes of a chunk may be smaller and the exact value is
/// tracking in the chunk header.
pub(crate) const SECTOR_SIZE: usize = 4096;

/// the size of the region file header.
pub(crate) const REGION_HEADER_SIZE: usize = 2 * SECTOR_SIZE;

/// size of header for each chunk in the region file. This header proceeds the
/// compressed chunk data.
pub(crate) const CHUNK_HEADER_SIZE: usize = 5;

/// Number of chunk slots in a region file (32 * 32).
const SLOT_COUNT: usize = 32 * 32;

/// Sectors reserved for the location table and the timestamp table.
const HEADER_SECTORS: u64 = REGION_HEADER_SIZE as u64 / SECTOR_SIZE as u64;

/// The location table occupies the first sector of the region file.
const LOCATION_TABLE_SIZE: usize = SECTOR_SIZE;

/// Maximum value encodable in the 3 byte offset field of a location entry, in
/// sectors (0xFFFFFF).
const MAX_LOCATION_OFFSET: u64 = 0x00FF_FFFF;

/// How many sectors a location entry's count byte can describe at most.
const MAX_SECTOR_COUNT: usize = u8::MAX as usize;

/// How a slot's location table entry is treated by the allocator.
///
/// The location table is untrusted input when a region file comes from a
/// damaged copy. `Live` means the entry is structurally plausible and owns its
/// sector range. `Damaged` means the entry cannot be used safely (out of bounds
/// or an alias of another slot's range); reads of the slot report an error and
/// writes relocate the chunk to a fresh, bounded append position.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SlotState {
    Empty,
    Live,
    Damaged,
}

/// A validated chunk header found while planning a read.
struct ChunkPlan {
    /// Number of compressed payload bytes following the 5 byte chunk header
    /// (the length field's value minus the compression scheme byte).
    payload_len: usize,
    compression_scheme: CompressionScheme,
}

/// A Minecraft Region, allowing reading and writing of chunk data to a stream (eg a
/// File). This does not concern itself with manipulating chunk data, users are
/// expected to use `fastnbt` or other deserialization method to manipulate the
/// chunk data itself.
///
/// If using a stream with `Read` and `Seek` you can only read chunk data. If
/// you want to be able to modify chunk data you also need a stream implementing
/// `Write`. [`File`][`std::fs::File`] implements these, as does [`Cursor<Vec<u8>>`][`std::io::Cursor`].
///
/// Region files that are damaged (truncated copies, corrupted length or offset
/// fields, aliased location entries) are opened defensively: bad slots produce
/// errors (or appear absent) rather than panicking, and writes to damaged slots
/// are relocated to safe sector positions instead of trusting the corrupted
/// offset. Well-formed region files follow the exact same on-disk layout and
/// save behaviour as before.
#[derive(Clone)]
pub struct Region<S> {
    stream: S,
    // Sorted sector boundaries used by the allocator. The last element is the
    // trailing end marker: the sector at which the next appended chunk is
    // written. For a well-formed file this is built exactly as in the original
    // implementation (every slot offset sorted, plus the end of the slot with
    // the greatest offset). For damaged files only trusted, non-aliased
    // boundaries are kept and the marker is the sector-aligned end of the
    // actual stream.
    offsets: Vec<u64>,
    // Classification of every one of the 1024 location slots, kept in sync
    // with the header bytes written through `set_header`.
    slot_states: Vec<SlotState>,
    // Raw 24-bit offset field of every location slot as last known by this
    // Region (0 for an empty entry). Used to keep freshly allocated positions
    // from aliasing an entry that is still present in the table.
    location_offsets: Vec<u64>,
}

impl<S> Region<S>
where
    S: Read + Seek,
{
    /// Load a region from an existing stream, meaning something that implements
    /// [`Read`] and [`Seek`]. This will assume a seek of zero is the start of
    /// the region. This does not load all region data into memory immediately.
    /// Chunks are read from the underlying stream when needed.
    ///
    /// The most obvious 'stream' is a file:
    /// ```no_run
    /// # use fastanvil::Region;
    /// # use fastanvil::Result;
    /// # use std::fs::File;
    /// # fn main() -> Result<()> {
    /// let file = File::open("foo.mca")?;
    /// let mut region = Region::from_stream(file)?;
    /// // manipulate region
    /// # Ok(())
    /// # }
    ///  ```
    ///
    /// If you have raw data, this can also be used by wrapping it in a [`Cursor`][`std::io::Cursor`]:
    ///
    /// ```no_run
    /// # use fastanvil::Region;
    /// # use fastanvil::Result;
    /// # use std::io::Cursor;
    /// # use std::fs::File;
    /// # fn main() -> Result<()> {
    /// let data: Vec<u8> = todo!("get data");
    /// let data = Cursor::new(data);
    /// let mut region = Region::from_stream(data)?;
    /// // manipulate region
    /// # Ok(())
    /// # }
    ///  ```
    ///
    /// A truncated or otherwise damaged location table is tolerated: entries
    /// that cannot be parsed are treated as empty or damaged slots rather than
    /// preventing the whole region from opening.
    pub fn from_stream(mut stream: S) -> Result<Self> {
        // Read the whole 4 KiB location table in one go. Short reads (a
        // truncated file) leave the missing tail zeroed, which reads as empty
        // slots.
        let mut table = [0u8; LOCATION_TABLE_SIZE];
        read_full_table(&mut stream, &mut table)?;

        let stream_len = stream.seek(SeekFrom::End(0))?;
        stream.seek(SeekFrom::Start(0))?;

        let (offsets, slot_states) = build_index(&mut stream, &table, stream_len)?;

        let mut location_offsets = vec![0u64; SLOT_COUNT];
        for slot in 0..SLOT_COUNT {
            let entry = &table[slot * 4..slot * 4 + 4];
            location_offsets[slot] =
                ((entry[0] as u64) << 16) | ((entry[1] as u64) << 8) | (entry[2] as u64);
        }

        Ok(Self {
            stream,
            offsets,
            slot_states,
            location_offsets,
        })
    }

    /// Read the chunk located at the chunk coordindates `x`, `z`. The chunk
    /// data returned is uncompressed NBT. `Ok(None)` means that the chunk does
    /// not exist, which will be the case if that chunk has not generated.  If
    /// `x` or `z` are outside `0..32`, [`Error::InvalidOffset`] is returned.
    ///
    /// A structurally present but corrupted slot returns `Err` (or is reported
    /// as absent by callers that choose to), and can never return bytes taken
    /// from a different slot.
    ///
    /// ```no_run
    /// # use fastanvil::Region;
    /// # use fastanvil::Result;
    /// # use std::fs::File;
    /// # fn main() -> Result<()> {
    /// let file = File::open("foo.mca")?;
    /// let mut region = Region::from_stream(file)?;
    ///
    /// // Get a chunk. May error for IO reasons, and may not be present, hence Result<Option>.
    /// let chunk = region.read_chunk(1,2).unwrap().unwrap();
    ///
    /// // Parse chunk data into a CurrentJavaChunk.
    /// let chunk: fastanvil::CurrentJavaChunk = fastnbt::from_bytes(&chunk).unwrap();
    /// # Ok(())
    /// # }
    ///  ```
    pub fn read_chunk(&mut self, x: usize, z: usize) -> Result<Option<Vec<u8>>> {
        // The decode chain runs on untrusted bytes. The structural validation
        // below already bounds every copy, but a third-party decoder meeting
        // genuinely malformed input should turn into an error instead of
        // killing the scanning process.
        match catch_unwind(AssertUnwindSafe(|| self.read_chunk_inner(x, z))) {
            Ok(result) => result,
            Err(_) => Err(corrupt_error("chunk decompression failed")),
        }
    }

    fn read_chunk_inner(&mut self, x: usize, z: usize) -> Result<Option<Vec<u8>>> {
        check_coords(x, z)?;
        let Some(plan) = self.plan_chunk(x, z)? else {
            return Ok(None);
        };

        match plan.compression_scheme {
            CompressionScheme::Zlib => {
                let mut decoder = flate2::write::ZlibDecoder::new(Vec::new());
                self.copy_payload(&plan, &mut decoder)?;
                Ok(Some(decoder.finish()?))
            }
            CompressionScheme::Gzip => {
                let mut decoder = flate2::write::GzDecoder::new(Vec::new());
                self.copy_payload(&plan, &mut decoder)?;
                Ok(Some(decoder.finish()?))
            }
            CompressionScheme::Uncompressed => {
                let mut buf = Vec::with_capacity(plan.payload_len);
                self.copy_payload(&plan, &mut buf)?;
                Ok(Some(buf))
            }
            CompressionScheme::Lz4 => {
                let mut decoder = Lz4DecoderWrapper::new(Vec::new());
                self.copy_payload(&plan, &mut decoder)?;
                Ok(Some(decoder.finish()?))
            }
        }
    }

    /// Validate the slot's location and chunk header and return the bounded
    /// plan for reading its payload.
    fn plan_chunk(&mut self, x: usize, z: usize) -> Result<Option<ChunkPlan>> {
        let slot = slot_index(x, z);
        let Some(loc) = self.location(x, z)? else {
            return Ok(None);
        };

        // A slot flagged during opening has an unusable/aliased location. In
        // particular this is what prevents an aliased header from handing out
        // another slot's bytes.
        if self.slot_states[slot] == SlotState::Damaged {
            return Err(corrupt_error(format!(
                "chunk slot ({x},{z}) has an invalid or conflicting location entry"
            )));
        }

        if loc.sectors == 0 || loc.offset > MAX_LOCATION_OFFSET {
            return Err(corrupt_error(format!(
                "chunk slot ({x},{z}) has an invalid location ({},{})",
                loc.offset, loc.sectors
            )));
        }

        let start = loc
            .offset
            .checked_mul(SECTOR_SIZE as u64)
            .ok_or_else(|| corrupt_error("chunk offset overflow"))?;

        self.stream.seek(SeekFrom::Start(start))?;
        let mut header = [0u8; CHUNK_HEADER_SIZE];
        self.stream.read_exact(&mut header)?;
        let meta = ChunkMeta::new(&header)?;

        // The length field includes the one compression-scheme byte, so the
        // payload is `length - 1`; `ChunkMeta::new` rejects a zero length.
        let payload_len = meta.compressed_len as usize;
        let window_bytes = (loc.sectors as usize)
            .checked_mul(SECTOR_SIZE)
            .ok_or_else(|| corrupt_error("sector window overflow"))?;

        // The complete record is the 4 byte length field plus `length` bytes
        // (scheme byte + payload), i.e. `CHUNK_HEADER_SIZE + payload_len`. It
        // must fit inside the sectors allocated by the location entry. This is
        // the bound that stops a corrupted length field from requesting a
        // multi-MiB/giant read or allocation.
        let record_len = CHUNK_HEADER_SIZE
            .checked_add(payload_len)
            .ok_or_else(|| corrupt_error("chunk length overflow"))?;
        if record_len > window_bytes {
            return Err(corrupt_error(format!(
                "chunk slot ({x},{z}) length {record_len} exceeds its {}-sector allocation ({window_bytes} bytes)",
                loc.sectors
            )));
        }

        Ok(Some(ChunkPlan {
            payload_len,
            compression_scheme: meta.compression_scheme,
        }))
    }

    /// Copy exactly the planned payload bytes from the stream (positioned right
    /// after the 5 byte chunk header) into `writer`, verifying the full bounded
    /// length was available. A short read means the file is truncated and is
    /// reported as an error rather than returning partial/foreign data.
    fn copy_payload<W: Write>(&mut self, plan: &ChunkPlan, writer: &mut W) -> Result<()> {
        let mut limited = (&mut self.stream).take(plan.payload_len as u64);
        let copied = io::copy(&mut limited, writer)?;
        if copied as usize != plan.payload_len {
            return Err(Error::IO(io::Error::new(
                io::ErrorKind::UnexpectedEof,
                "truncated chunk data",
            )));
        }
        Ok(())
    }

    /// Get the location of the chunk in the stream.
    pub(crate) fn location(&mut self, x: usize, z: usize) -> Result<Option<ChunkLocation>> {
        check_coords(x, z)?;

        self.stream.seek(SeekFrom::Start(header_pos(x, z)))?;

        let mut buf = [0u8; 4];
        match self.stream.read_exact(&mut buf[..]) {
            Ok(()) => {}
            // A region truncated inside its location table simply has no
            // readable entry for this slot.
            Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => return Ok(None),
            Err(e) => return Err(Error::IO(e)),
        }

        let mut offset = 0u64;
        offset |= (buf[0] as u64) << 16;
        offset |= (buf[1] as u64) << 8;
        offset |= buf[2] as u64;
        let sectors = buf[3] as u64;

        Ok((offset != 0 || sectors != 0).then_some(ChunkLocation { offset, sectors }))
    }

    /// Return the inner buffer used. The buffer is rewound to the logical end
    /// of the region data. If the region does not contain any chunk the position is at
    /// the end of the header. If saving to disk you should truncate the file to
    /// this position to ensure the file is saved with the correct padding bytes.
    ///
    /// # Examples
    /// This can be used to truncate a region file after manipulating it to save
    /// disk space.
    /// ```no_run
    /// # use fastanvil::Region;
    /// # use fastanvil::Result;
    /// # use std::io::Seek;
    /// # use std::fs::File;
    /// # fn main() -> Result<()> {
    /// let file = File::open("foo.mca")?;
    /// let mut region = Region::from_stream(file)?;
    /// // manipulate region
    ///
    /// // recover the file object in order to make sure the file is the correct
    /// // size on disk. The seek head is left at the exact end of the region data,
    /// // including required padding.
    /// let mut file = region.into_inner()?;
    /// let len = file.stream_position()?;
    /// file.set_len(len)?;
    /// # Ok(())
    /// # }
    ///  ```
    pub fn into_inner(mut self) -> io::Result<S> {
        // pop the trailing end marker so the second-last boundary is the last
        // allocated chunk start, matching the historical save-point logic.
        self.offsets.pop();
        let Some(offset) = self.offsets.pop() else {
            self.stream
                .seek(SeekFrom::Start(REGION_HEADER_SIZE as u64))?;
            return Ok(self.stream);
        };

        match chunk_record_end(&mut self.stream, offset) {
            Ok(logical_end) => {
                self.stream.seek(SeekFrom::Start(logical_end))?;
            }
            // If the boundary's header is unreadable (a damaged file), leave the
            // stream at its actual end so callers' truncation is a no-op and
            // the writes already made are preserved.
            Err(_) => {
                self.stream.seek(SeekFrom::End(0))?;
            }
        }
        Ok(self.stream)
    }

    /// Create an iterator for the chunks of the region. Chunks not present in
    /// the file are skipped.
    pub fn iter(&mut self) -> RegionIter<'_, S> {
        RegionIter::new(self)
    }

    fn chunk_meta(&self, compressed_chunk_size: u32, scheme: CompressionScheme) -> [u8; 5] {
        let mut buf = [0u8; 5];
        let mut c = Cursor::new(buf.as_mut_slice());

        // size written to disk includes the byte representing the compression
        // scheme, so +1.
        c.write_u32::<BigEndian>(compressed_chunk_size + 1).unwrap();
        c.write_u8(scheme as u8).unwrap();

        buf
    }
}

impl<S> Region<S>
where
    S: Read + Write + Seek,
{
    /// Create an new empty region. **The provided stream will be overwritten**, and
    /// will assume a seek to 0 is the start of the region. The stream needs
    /// read, write, and seek, like a file provides.
    pub fn create(mut stream: S) -> Result<Self> {
        stream.rewind()?;
        stream.write_all(&[0; REGION_HEADER_SIZE])?;

        Ok(Self {
            stream,
            offsets: vec![2], // 2 is the end of the header
            slot_states: vec![SlotState::Empty; SLOT_COUNT],
            location_offsets: vec![0; SLOT_COUNT],
        })
    }

    /// Write the given uncompressed NBT chunk data to the chunk coordinates x,
    /// z.
    ///
    /// The chunk data will be compressed with zlib by default. You can use
    /// write_compressed_chunk if you want more control. If `x` or `z` are
    /// outside `0..32`, [`Error::InvalidOffset`] is returned.
    pub fn write_chunk(&mut self, x: usize, z: usize, uncompressed_chunk: &[u8]) -> Result<()> {
        let mut buf = vec![];
        let mut enc = ZlibEncoder::new(uncompressed_chunk, Compression::fast());
        enc.read_to_end(&mut buf)?;
        self.write_compressed_chunk(x, z, CompressionScheme::Zlib, &buf)
    }

    /// Low level method to write the given compressed chunk data to the stream.
    ///
    /// It is the callers responsibility to make sure the compression scheme
    /// matches the compression used. If `x` or `z` are outside `0..32`,
    /// [`Error::InvalidOffset`] is returned.
    ///
    /// Writing to a slot whose existing location entry is corrupted or aliased
    /// succeeds: the chunk is written at a fresh, bounded append position and
    /// the slot header is repointed there, leaving unrelated good slots
    /// untouched.
    pub fn write_compressed_chunk(
        &mut self,
        x: usize,
        z: usize,
        scheme: CompressionScheme,
        compressed_chunk: &[u8],
    ) -> Result<()> {
        check_coords(x, z)?;
        let required_sectors = required_sector_count(compressed_chunk.len())?;
        if required_sectors > MAX_SECTOR_COUNT {
            return Err(Error::ChunkTooLarge);
        }
        let required = required_sectors as u64;

        let slot = slot_index(x, z);
        let state = self.slot_states[slot];
        let loc = self.location(x, z)?;

        // A location offset shared with another table entry is an alias group.
        // Even when this slot was chosen as the group's owner at open, writing
        // in place would leave the group aliased and a reopen-time owner vote
        // could hand the slot back as the loser; relocate to a unique home.
        let aliased = loc
            .as_ref()
            .is_some_and(|loc| self.location_offsets.iter().filter(|o| **o == loc.offset).count() > 1);

        match state {
            SlotState::Empty => {
                // The slot header is zero (or its table bytes unreadable): append.
                self.append_chunk(x, z, required, scheme, compressed_chunk)
            }
            SlotState::Damaged => {
                // Never write through the untrusted/corrupt offset: that is the
                // path that clobbered headers and neighbouring chunks. Relocate.
                self.append_chunk(x, z, required, scheme, compressed_chunk)
            }
            SlotState::Live if aliased => {
                // The slot shares its offset with another table entry: relocate
                // to a unique home so a reopen-time alias vote cannot lose it.
                self.append_chunk(x, z, required, scheme, compressed_chunk)
            }
            SlotState::Live => {
                let Some(loc) = loc else {
                    return self.append_chunk(x, z, required, scheme, compressed_chunk);
                };

                match self.offsets.binary_search(&loc.offset) {
                    Ok(i) if i + 1 < self.offsets.len() => {
                        let start_offset = self.offsets[i];
                        let end_offset = self.offsets[i + 1];
                        let available_sectors = end_offset.saturating_sub(start_offset);

                        if required <= available_sectors {
                            // We fit in the current gap in the file.
                            self.set_chunk(start_offset, scheme, compressed_chunk)?;
                            self.set_header(x, z, start_offset, required_sectors)?;
                        } else {
                            // We do not fit in the current gap, need to find a new
                            // home for this chunk.
                            self.offsets.remove(i); // this chunk will no longer be here.
                            self.append_chunk(x, z, required, scheme, compressed_chunk)?;
                        }
                        Ok(())
                    }
                    // The cached boundary map does not contain this slot's
                    // offset (should not happen for a Live slot): append at the
                    // safe end marker instead of indexing blindly.
                    _ => self.append_chunk(x, z, required, scheme, compressed_chunk),
                }
            }
        }
    }

    /// Remove the chunk at the chunk location with the coordinates x and z.
    ///
    /// If you are stripping chunks from regions to save disk space, you should
    /// instead iterate through the chunks of the region, and write the desired
    /// chunks to a new region, and write that to disk. This will ensure chunks are
    /// compactly stored with no gaps.
    pub fn remove_chunk(&mut self, x: usize, z: usize) -> Result<()> {
        check_coords(x, z)?;
        let slot = slot_index(x, z);
        let was_live = self.slot_states[slot] == SlotState::Live;

        let Some(loc) = self.location(x, z)? else {
            return Ok(());
        };

        // zero the region header for the chunk
        self.set_header(x, z, 0, 0)?;

        // Remove the offset boundary of this slot. For an aliased/damaged slot
        // its offset may belong to another (owner) slot's boundary, so only
        // touch the map when this slot was the live owner of its offset.
        if was_live {
            if let Ok(i) = self.offsets.binary_search(&loc.offset) {
                self.offsets.remove(i);
            }
        }

        Ok(())
    }

    /// Append a chunk at the current end marker (skipping any sector offset
    /// still used by a location table entry, including stale corrupt ones) and
    /// advance the marker.
    fn append_chunk(
        &mut self,
        x: usize,
        z: usize,
        required_sectors: u64,
        scheme: CompressionScheme,
        chunk: &[u8],
    ) -> Result<()> {
        let marker = *self
            .offsets
            .last()
            .ok_or_else(|| corrupt_error("region offset map is empty"))?;

        // Choose a sector that no table entry currently points at. Starting at
        // the end marker matters for layout compatibility on healthy files
        // (the marker is already the historical append position); the scan only
        // advances when a damaged stale entry happens to occupy the marker.
        let mut offset = marker.max(HEADER_SECTORS);
        while self.location_offsets.contains(&offset) {
            offset = offset
                .checked_add(1)
                .ok_or_else(|| Error::ChunkTooLarge)?;
            if offset > MAX_LOCATION_OFFSET {
                return Err(Error::ChunkTooLarge);
            }
        }

        // Keep the boundary list as [..., chunk_start, end_marker]. When the
        // collision scan moved the start off the old marker, replace that
        // watermark in place before pushing the new end marker.
        if offset != marker {
            if let Some(last) = self.offsets.last_mut() {
                *last = offset;
            }
        }
        let new_end = offset
            .checked_add(required_sectors)
            .ok_or_else(|| Error::ChunkTooLarge)?;
        self.offsets.push(new_end);

        self.set_chunk(offset, scheme, chunk)?;
        self.pad()?;
        self.set_header(x, z, offset, required_sectors as usize)?;
        Ok(())
    }

    /// Write the chunk data to the given offset, does no checking.
    fn set_chunk(&mut self, offset: u64, scheme: CompressionScheme, chunk: &[u8]) -> Result<()> {
        let byte_offset = offset
            .checked_mul(SECTOR_SIZE as u64)
            .ok_or_else(|| corrupt_error("chunk offset overflow"))?;
        self.stream.seek(SeekFrom::Start(byte_offset))?;

        // Sector-count validation upstream guarantees the record fits in 255
        // sectors, so the compressed length is well within u32.
        let compressed_len = u32::try_from(chunk.len()).map_err(|_| Error::ChunkTooLarge)?;
        self.stream
            .write_all(&self.chunk_meta(compressed_len, scheme))?;

        self.stream.write_all(chunk)?;
        Ok(())
    }

    fn pad(&mut self) -> Result<()> {
        let current_end = unstable_stream_len(&mut self.stream)? as usize;
        let padded_end = unstable_div_ceil(current_end, SECTOR_SIZE) * SECTOR_SIZE;
        let pad_len = padded_end - current_end;
        self.stream.write_all(&vec![0; pad_len])?;
        Ok(())
    }

    /// Write to the header for the given chunk.
    fn set_header(
        &mut self,
        x: usize,
        z: usize,
        offset: u64,
        new_sector_count: usize,
    ) -> Result<()> {
        if new_sector_count > MAX_SECTOR_COUNT {
            return Err(Error::ChunkTooLarge);
        }
        if offset > MAX_LOCATION_OFFSET {
            return Err(Error::ChunkTooLarge);
        }

        let mut buf = [0u8; 4];
        buf[0] = ((offset & 0xFF0000) >> 16) as u8;
        buf[1] = ((offset & 0x00FF00) >> 8) as u8;
        buf[2] = (offset & 0x0000FF) as u8;
        buf[3] = new_sector_count as u8;

        // seek to header
        self.stream.seek(SeekFrom::Start(header_pos(x, z)))?;
        self.stream.write_all(&buf)?;

        let slot = slot_index(x, z);
        self.location_offsets[slot] = offset;
        self.slot_states[slot] = if offset == 0 && new_sector_count == 0 {
            SlotState::Empty
        } else {
            SlotState::Live
        };
        Ok(())
    }
}

/// Various compression schemes that NBT data is typically compressed with.
#[derive(Debug, TryFromPrimitive)]
#[repr(u8)]
pub enum CompressionScheme {
    Gzip = 1,
    Zlib = 2,
    Uncompressed = 3,
    Lz4 = 4,
}

pub struct RegionIter<'a, S>
where
    S: Read + Seek,
{
    inner: &'a mut Region<S>,
    index: usize,
}

impl<'a, S> RegionIter<'a, S>
where
    S: Read + Seek,
{
    fn new(inner: &'a mut Region<S>) -> Self {
        Self { inner, index: 0 }
    }

    fn next_xz(&mut self) -> Option<(usize, usize)> {
        let index = self.index;
        self.index += 1;

        if index == SLOT_COUNT {
            return None;
        }

        let x = index % 32;
        let z = index / 32;
        Some((x, z))
    }
}
pub struct ChunkData {
    pub x: usize,
    pub z: usize,
    pub data: Vec<u8>,
}

impl<'a, S> Iterator for RegionIter<'a, S>
where
    S: Read + Seek,
{
    type Item = Result<ChunkData>;

    fn next(&mut self) -> Option<Self::Item> {
        while let Some((x, z)) = self.next_xz() {
            let c = self.inner.read_chunk(x, z);

            match c {
                Ok(Some(c)) => return Some(Ok(ChunkData { x, z, data: c })),
                Ok(None) => {} // chunk absent, fine.
                Err(e) => return Some(Err(e)),
            }
        }

        None
    }
}

// copied from rust std unstable_div_ceil function
pub const fn unstable_div_ceil(lhs: usize, rhs: usize) -> usize {
    let d = lhs / rhs;
    let r = lhs % rhs;
    if r > 0 && rhs > 0 {
        d + 1
    } else {
        d
    }
}

fn unstable_stream_len(seek: &mut impl Seek) -> Result<u64> {
    let old_pos = seek.stream_position()?;
    let len = seek.seek(SeekFrom::End(0))?;

    // Avoid seeking a third time when we were already at the end of the
    // stream. The branch is usually way cheaper than a seek operation.
    if old_pos != len {
        seek.seek(SeekFrom::Start(old_pos))?;
    }

    Ok(len)
}

fn header_pos(x: usize, z: usize) -> u64 {
    (4 * ((x % 32) + (z % 32) * 32)) as u64
}

fn check_coords(x: usize, z: usize) -> Result<()> {
    if x >= 32 || z >= 32 {
        return Err(Error::InvalidOffset(x as isize, z as isize));
    }
    Ok(())
}

fn slot_index(x: usize, z: usize) -> usize {
    (z % 32) * 32 + (x % 32)
}

/// Number of sectors needed to store a chunk record of `payload_len` bytes
/// (the compressed payload, excluding the 5 byte chunk header).
fn required_sector_count(payload_len: usize) -> Result<usize> {
    let record_len = CHUNK_HEADER_SIZE
        .checked_add(payload_len)
        .ok_or_else(|| Error::ChunkTooLarge)?;
    Ok(unstable_div_ceil(record_len, SECTOR_SIZE))
}

fn corrupt_error(message: impl Into<String>) -> Error {
    Error::IO(io::Error::new(io::ErrorKind::InvalidData, message.into()))
}

/// Read up to `buf.len()` bytes, tolerating an early EOF (the location table
/// of a truncated file is zero-padded by the caller's buffer).
fn read_full_table<R: Read>(stream: &mut R, buf: &mut [u8]) -> Result<()> {
    let mut filled = 0;
    while filled < buf.len() {
        match stream.read(&mut buf[filled..]) {
            Ok(0) => break,
            Ok(n) => filled += n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(Error::IO(e)),
        }
    }
    Ok(())
}

/// Compute the sector-aligned logical end of the chunk record whose 5 byte
/// header starts at `offset_sector`. Uses wide arithmetic so a corrupted
/// length field can never overflow.
fn chunk_record_end<R: Read + Seek>(stream: &mut R, offset_sector: u64) -> io::Result<u64> {
    let byte_start = offset_sector
        .checked_mul(SECTOR_SIZE as u64)
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "offset overflow"))?;
    stream.seek(SeekFrom::Start(byte_start))?;
    let length_field = stream.read_u32::<BigEndian>()?;

    // The length field counts the compression scheme byte, and the field
    // itself occupies 4 bytes, so the record spans `length_field + 4` bytes
    // from the sector start.
    let record_end = (byte_start as u128) + (length_field as u128) + 4;
    let aligned = record_end.div_ceil(SECTOR_SIZE as u128) * SECTOR_SIZE as u128;
    u64::try_from(aligned)
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "logical end overflow"))
}

/// One plausible location claim while building the initial index.
#[derive(Clone, Copy, Debug)]
struct Claim {
    slot: usize,
    offset: u64,
    sectors: u64,
}

/// Parse the location table and build the allocator boundary list plus the
/// per-slot state.
///
/// For a table where every non-empty entry is structurally plausible and no two
/// slots share an offset, the boundary list is constructed with the historical
/// algorithm (sorted raw offsets plus the end marker derived from the slot with
/// the greatest offset), so well-formed files keep identical layout and save
/// bytes. When corruption is present, only trusted boundaries survive and the
/// marker is the sector-aligned end of the actual stream, keeping every write
/// bounded by the data actually present.
fn build_index<S>(stream: &mut S, table: &[u8; LOCATION_TABLE_SIZE], stream_len: u64) -> Result<(Vec<u64>, Vec<SlotState>)>
where
    S: Read + Seek,
{
    let mut raw = [(0u64, 0u64); SLOT_COUNT];
    let mut raw_offsets: Vec<u64> = Vec::with_capacity(SLOT_COUNT);
    let mut max_offset = 0u64;
    let mut max_offset_sectors = 0u64;

    for slot in 0..SLOT_COUNT {
        let entry = &table[slot * 4..slot * 4 + 4];
        let offset = ((entry[0] as u64) << 16) | ((entry[1] as u64) << 8) | (entry[2] as u64);
        let sectors = entry[3] as u64;
        if offset != 0 || sectors != 0 {
            raw[slot] = (offset, sectors);
            raw_offsets.push(offset);
            // Strict `>` keeps the first slot encountered on ties, matching
            // the original construction.
            if offset > max_offset {
                max_offset = offset;
                max_offset_sectors = sectors;
            }
        }
    }

    let file_sectors_ceil = stream_len.div_ceil(SECTOR_SIZE as u64);
    let mut states = vec![SlotState::Empty; SLOT_COUNT];
    let mut claims: Vec<Claim> = Vec::new();

    for slot in 0..SLOT_COUNT {
        let (offset, sectors) = raw[slot];
        if offset == 0 && sectors == 0 {
            continue;
        }

        let header_in_file = offset
            .checked_mul(SECTOR_SIZE as u64)
            .and_then(|start| start.checked_add(CHUNK_HEADER_SIZE as u64))
            .map(|header_end| header_end <= stream_len)
            .unwrap_or(false);
        // The claimed sector extent must stay within the stream's sector-rounded
        // length. A count byte corrupted to a large value (or an extent running
        // past a truncated copy) must not become the append watermark, or a
        // tiny write could seek hundreds of sectors past EOF and balloon the
        // logical file size. Healthy files always satisfy this.
        let extent_in_file = offset
            .checked_add(sectors)
            .map(|end_sector| end_sector <= file_sectors_ceil)
            .unwrap_or(false);
        let bounds_sane = sectors >= 1
            && sectors <= MAX_SECTOR_COUNT as u64
            && offset >= 2
            && offset <= MAX_LOCATION_OFFSET
            && extent_in_file;

        if header_in_file && bounds_sane {
            states[slot] = SlotState::Live;
            claims.push(Claim {
                slot,
                offset,
                sectors,
            });
        } else {
            states[slot] = SlotState::Damaged;
        }
    }

    // Detect slots that alias the exact same sector start. Such entries cannot
    // both be handed out as distinct chunks; keep the best-supported owner
    // (valid chunk record, length consistent with the claimed window, then
    // lowest slot index) and mark the rest damaged.
    claims.sort_by(|a, b| a.offset.cmp(&b.offset).then(a.slot.cmp(&b.slot)));
    let mut group_start = 0;
    while group_start < claims.len() {
        let offset = claims[group_start].offset;
        let mut group_end = group_start + 1;
        while group_end < claims.len() && claims[group_end].offset == offset {
            group_end += 1;
        }
        if group_end - group_start > 1 {
            let group = &claims[group_start..group_end];
            let owner = choose_alias_owner(stream, group)?;
            for claim in group {
                if claim.slot != owner {
                    states[claim.slot] = SlotState::Damaged;
                }
            }
        }
        group_start = group_end;
    }

    let has_damaged = states.iter().any(|s| *s == SlotState::Damaged);

    let mut offsets = if !has_damaged {
        // Historical construction for an entirely well-formed location table.
        let mut offsets = raw_offsets;
        offsets.sort_unstable();
        // we add an offset representing the end of sectors that are in use.
        offsets.push(max_offset + max_offset_sectors);
        offsets
    } else {
        let mut trusted: Vec<u64> = claims
            .iter()
            .filter(|c| states[c.slot] == SlotState::Live)
            .map(|c| c.offset)
            .collect();
        trusted.sort_unstable();
        trusted.dedup();
        // Append at the sector-aligned end of the actual stream. Every trusted
        // start has its 5 byte header inside the file and no trusted offset
        // equals this marker (an offset at the final sector would not have its
        // header fully present).
        trusted.push(file_sectors_ceil);
        trusted
    };

    // The first two sectors hold the location and timestamp tables. The
    // trailing marker is where the next append writes, so it must never point
    // inside the header -- a degenerate/truncated table with no usable entries
    // otherwise yields a marker of 0 and the first write would overwrite the
    // location table. Every well-formed non-empty region already has a marker
    // of at least 3, so this only affects damaged/empty inputs.
    if let Some(marker) = offsets.last_mut() {
        if *marker < HEADER_SECTORS {
            *marker = HEADER_SECTORS;
        }
    }

    Ok((offsets, states))
}

/// Pick the owner slot of a group of location entries sharing one offset.
fn choose_alias_owner<S>(stream: &mut S, group: &[Claim]) -> Result<usize>
where
    S: Read + Seek,
{
    let mut best_slot = group[0].slot;
    let mut best_score = i32::MIN;

    for claim in group {
        let score = alias_record_score(stream, claim)?;
        if score > best_score || (score == best_score && claim.slot < best_slot) {
            best_score = score;
            best_slot = claim.slot;
        }
    }
    Ok(best_slot)
}

/// Heuristic evidence that the record at a claim's offset really is a chunk
/// belonging to that location entry. Never allocates based on the length.
fn alias_record_score<S>(stream: &mut S, claim: &Claim) -> Result<i32>
where
    S: Read + Seek,
{
    let start = claim
        .offset
        .checked_mul(SECTOR_SIZE as u64)
        .ok_or_else(|| corrupt_error("alias offset overflow"))?;
    if stream.seek(SeekFrom::Start(start)).is_err() {
        return Ok(0);
    }
    let mut header = [0u8; CHUNK_HEADER_SIZE];
    if stream.read_exact(&mut header).is_err() {
        return Ok(0);
    }
    let Ok(meta) = ChunkMeta::new(&header) else {
        return Ok(0);
    };

    let mut score = 2; // recognizable scheme and non-zero length
    // Wide arithmetic: a corrupted length field can be near u32::MAX.
    let record_len = (CHUNK_HEADER_SIZE as u64) + (meta.compressed_len as u64);
    let window = (claim.sectors as u64) * (SECTOR_SIZE as u64);
    if record_len <= window {
        score += 1;
    }
    let needed_sectors = unstable_div_ceil(record_len as usize, SECTOR_SIZE);
    if needed_sectors == claim.sectors as usize {
        score += 1;
    }
    Ok(score)
}

#[derive(Debug)]
pub struct ChunkLocation {
    /// The offset, in units of 4kiB sectors, into the region file this chunk is
    /// located at. Offset 0 is the start of the file.
    pub offset: u64,

    /// The number of 4 kiB sectors that this chunk occupies in the region file.
    pub sectors: u64,
}

/// Encodes how the NBT-Data is compressed
#[derive(Debug)]
struct ChunkMeta {
    pub compressed_len: u32,
    pub compression_scheme: CompressionScheme,
}

impl ChunkMeta {
    fn new(mut data: &[u8]) -> Result<Self> {
        let len = data.read_u32::<BigEndian>()?;
        let scheme = data.read_u8()?;
        let scheme =
            CompressionScheme::try_from(scheme).map_err(|_| Error::UnknownCompression(scheme))?;

        // The length includes the compression scheme byte. A zero length (a
        // common corruption, e.g. an overwritten length field) makes `len - 1`
        // underflow; reject it as corrupt instead.
        if len == 0 {
            return Err(corrupt_error("chunk length field is zero"));
        }

        Ok(Self {
            compressed_len: len - 1, // this len include the compression byte.
            compression_scheme: scheme,
        })
    }
}

/// Wrapper type used to decompress a LZ4 chunk, needed because
/// `lz4_java_wrc::Lz4BlockInput` expects a reader as input, while the bounded
/// payload copy in [`Region::read_chunk_inner`] feeds a decoder that can be
/// written to. The solution is to use an intermediate buffer, and decompress
/// on the call to `.finish()`.
pub struct Lz4DecoderWrapper<W: Write> {
    buf: Vec<u8>,
    write_to: W,
}

impl<W: Write> Lz4DecoderWrapper<W> {
    pub fn new(write_to: W) -> Self {
        Self {
            buf: vec![],
            write_to,
        }
    }

    pub fn finish(mut self) -> Result<W> {
        let mut decoder = lz4_java_wrc::Lz4BlockInput::new(Cursor::new(self.buf));
        io::copy(&mut decoder, &mut self.write_to)?;

        Ok(self.write_to)
    }
}

impl<W: Write> Write for Lz4DecoderWrapper<W> {
    fn write(&mut self, data: &[u8]) -> std::io::Result<usize> {
        self.buf.extend_from_slice(data);
        Ok(data.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}
