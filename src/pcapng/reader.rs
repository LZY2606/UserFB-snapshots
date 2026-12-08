use crate::blocks::PcapBlockOwned;
use crate::error::PcapError;
use crate::pcapng::*;
use crate::traits::PcapReaderIterator;
use crate::read_u32_e;
use circular::Buffer;
use nom::{Needed, Offset};
use std::io::Read;

/// Parsing iterator over pcap-ng data (streaming version)
///
/// ## Pcap-NG Reader
///
/// This reader is a streaming parser based on a circular buffer, which means memory
/// usage is constant, and that it can be used to parse huge files or infinite streams.
/// It creates an abstraction over any input providing the `Read` trait, and takes care
/// of managing the circular buffer to provide an iterator-like interface.
///
/// The first call to `next` should return the a Section Header Block (SHB), marking the start of a
/// new section.
/// For each section, calls to `next` will return blocks, some of them containing data (SPB, EPB),
/// and others containing information (IDB, NRB, etc.).
///
/// Some information must be stored (for ex. the data link type from the IDB) to be able to parse
/// following block contents. Usually, a list of interfaces must be stored, with the data link type
/// and capture length, for each section. These values are used when parsing Enhanced Packet Blocks
/// (which gives an interface ID - the index, starting from 0) and Simple Packet Blocks (which
/// assume an interface index of 0).
///
/// The size of the circular buffer has to be big enough for at least one complete block. Using a
/// larger value (at least 65k) is advised to avoid frequent reads and buffer shifts.
///
/// **There are precautions to take when reading multiple blocks before consuming data. See
/// [`PcapReaderIterator`] for details.**
///
/// ## Example
///
/// ```rust
/// use pcap_parser::*;
/// use pcap_parser::traits::PcapReaderIterator;
/// use std::fs::File;
///
/// # let path = "assets/test001-le.pcapng";
/// let file = File::open(path).unwrap();
/// let mut num_blocks = 0;
/// let mut reader = PcapNGReader::new(65536, file).expect("PcapNGReader");
/// let mut if_linktypes = Vec::new();
/// let mut last_incomplete_index = 0;
/// loop {
///     match reader.next() {
///         Ok((offset, block)) => {
///             println!("got new block");
///             num_blocks += 1;
///             match block {
///             PcapBlockOwned::NG(Block::SectionHeader(ref _shb)) => {
///                 // starting a new section, clear known interfaces
///                 if_linktypes = Vec::new();
///             },
///             PcapBlockOwned::NG(Block::InterfaceDescription(ref idb)) => {
///                 if_linktypes.push(idb.linktype);
///             },
///             PcapBlockOwned::NG(Block::EnhancedPacket(ref epb)) => {
///                 assert!((epb.if_id as usize) < if_linktypes.len());
///                 let linktype = if_linktypes[epb.if_id as usize];
///                 #[cfg(feature="data")]
///                 let res = pcap_parser::data::get_packetdata(epb.data, linktype, epb.caplen as usize);
///             },
///             PcapBlockOwned::NG(Block::SimplePacket(ref spb)) => {
///                 assert!(if_linktypes.len() > 0);
///                 let linktype = if_linktypes[0];
///                 let blen = (spb.block_len1 - 16) as usize;
///                 #[cfg(feature="data")]
///                 let res = pcap_parser::data::get_packetdata(spb.data, linktype, blen);
///             },
///             PcapBlockOwned::NG(_) => {
///                 // can be statistics (ISB), name resolution (NRB), etc.
///                 eprintln!("unsupported block");
///             },
///             PcapBlockOwned::Legacy(_)
///             | PcapBlockOwned::LegacyHeader(_) => unreachable!(),
///             }
///             reader.consume(offset);
///         },
///         Err(PcapError::Eof) => break,
///         Err(PcapError::Incomplete(_)) => {
///             if last_incomplete_index == num_blocks {
///                 eprintln!("Could not read complete data block.");
///                 eprintln!("Hint: the reader buffer size may be too small, or the input file may be truncated.");
///                 break;
///             }
///             last_incomplete_index = num_blocks;
///             reader.refill().expect("Could not refill reader");
///             continue;
///         },
///         Err(e) => panic!("error while reading: {:?}", e),
///     }
/// }
/// println!("num_blocks: {}", num_blocks);
/// ```
pub struct PcapNGReader<R>
where
    R: Read,
{
    info: CurrentSectionInfo,
    reader: R,
    buffer: Buffer,
    consumed: usize,
    reader_exhausted: bool,
}

impl<R> PcapNGReader<R>
where
    R: Read,
{
    /// Creates a new `PcapNGReader<R>` with the provided buffer capacity.
    pub fn new(capacity: usize, reader: R) -> Result<PcapNGReader<R>, PcapError<&'static [u8]>> {
        let buffer = Buffer::with_capacity(capacity);
        Self::from_buffer(buffer, reader)
    }
    /// Creates a new `PcapNGReader<R>` using the provided `Buffer`.
    pub fn from_buffer(
        mut buffer: Buffer,
        mut reader: R,
    ) -> Result<PcapNGReader<R>, PcapError<&'static [u8]>> {
        // The first block of a pcap-ng stream is always a Section Header Block.
        // A single `Read` is not guaranteed to return the whole SHB: live
        // sockets and pipes, as well as chunking readers, may deliver only a
        // handful of bytes on the first call. Keep filling the buffer until
        // the SHB can be parsed, the source reaches EOF, or a definitive
        // parse error is encountered. The buffer stays bounded by its capacity.
        let info = loop {
            match parse_sectionheaderblock(buffer.data()) {
                Ok((_rem, shb)) => {
                    let mut info = CurrentSectionInfo::default();
                    info.big_endian = shb.big_endian();
                    break info;
                }
                Err(nom::Err::Error(e)) | Err(nom::Err::Failure(e)) => {
                    return Err(e.to_owned_vec());
                }
                Err(nom::Err::Incomplete(needed)) => {
                    let sz = fill_buffer(&mut buffer, &mut reader)?;
                    if sz == 0 {
                        // Source ended before the first SHB was complete.
                        return Err(Self::incomplete_error(needed));
                    }
                }
            }
        };
        // do not consume
        Ok(PcapNGReader {
            info,
            reader,
            buffer,
            consumed: 0,
            reader_exhausted: false,
        })
    }

    /// Map a nom `Incomplete` hint to the crate error.
    fn incomplete_error(needed: Needed) -> PcapError<&'static [u8]> {
        match needed {
            Needed::Size(n) => PcapError::Incomplete(n.into()),
            Needed::Unknown => PcapError::Incomplete(0),
        }
    }

    /// Decode the total length of the block starting at `data[0]`, once the
    /// 8-byte block header (and, for a Section Header, its Byte-Order Magic)
    /// is available.
    ///
    /// Endianness is taken from the block itself. A multi-section file can
    /// switch byte order at any SHB, so decoding a half-buffered new SHB with
    /// the *previous* section's flag would yield a bogus length (for example
    /// `00 00 00 38` read little-endian) and a spurious `BufferTooSmall`.
    fn declared_block_len(data: &[u8], section_big_endian: bool) -> Option<usize> {
        if data.len() < 8 {
            return None;
        }
        let big_endian = if data[..4] == SHB_MAGIC.to_le_bytes() {
            // The SHB block type has identical wire bytes in both byte orders;
            // the Byte-Order Magic at offset 8 determines the order, so all 12
            // header bytes must be present before decoding the length field.
            if data.len() < 12 {
                return None;
            }
            data[8..12] != BOM_MAGIC.to_le_bytes()
        } else {
            section_big_endian
        };
        Some(read_u32_e!(&data[4..8], big_endian) as usize)
    }
}

/// Compact the buffer and perform one read into all the contiguous free space.
///
/// Returns the number of bytes read (`0` means the source reached EOF). A
/// blocking `Read` returns as soon as some data is available and never waits
/// for the destination slice to fill, so requesting the whole free space lets
/// sockets and pipes deliver large chunks instead of one syscall per block.
fn fill_buffer<R: Read>(
    buffer: &mut Buffer,
    reader: &mut R,
) -> Result<usize, PcapError<&'static [u8]>> {
    buffer.shift();
    let space = buffer.space();
    if space.is_empty() {
        // The capacity is fully occupied while the parser still wants more
        // bytes: the current block cannot fit in the configured buffer.
        return Err(PcapError::BufferTooSmall);
    }
    let sz = reader.read(space).or(Err(PcapError::ReadError))?;
    buffer.fill(sz);
    Ok(sz)
}

impl<R> PcapReaderIterator for PcapNGReader<R>
where
    R: Read,
{
    fn next(&mut self) -> Result<(usize, PcapBlockOwned<'_>), PcapError<&[u8]>> {
        // All buffered bytes have been consumed and the underlying reader is
        // exhausted: the stream is finished.
        if self.buffer.available_data() == 0 && self.reader_exhausted {
            return Err(PcapError::Eof);
        }
        let data = self.buffer.data();
        let parse = if self.info.big_endian {
            parse_block_be
        } else {
            parse_block_le
        };
        match parse(data) {
            Ok((rem, b)) => {
                let offset = data.offset(rem);
                if let Block::SectionHeader(ref shb) = b {
                    // a new section may switch byte order
                    self.info.big_endian = shb.big_endian();
                }
                Ok((offset, PcapBlockOwned::from(b)))
            }
            Err(nom::Err::Error(e)) | Err(nom::Err::Failure(e)) => Err(e),
            Err(nom::Err::Incomplete(needed)) => {
                if self.reader_exhausted {
                    // expected more bytes but reader is EOF, truncated pcap?
                    return Err(PcapError::UnexpectedEof);
                }
                // If the header advertises a block larger than the buffer
                // capacity, no refill can ever assemble it: report the
                // dedicated error instead of looping forever.
                if let Some(total) = Self::declared_block_len(data, self.info.big_endian) {
                    if total > self.buffer.capacity() {
                        return Err(PcapError::BufferTooSmall);
                    }
                }
                Err(match needed {
                    Needed::Size(n) => PcapError::Incomplete(n.into()),
                    Needed::Unknown => PcapError::Incomplete(0),
                })
            }
        }
    }
    fn consume(&mut self, offset: usize) {
        self.consumed += offset;
        // Advance the read position. `Buffer::consume` moves the remaining
        // data to the front once the position passes half the capacity; we
        // must not shift on every block, because memmoving the whole buffered
        // prefix for each small block makes throughput degrade as the buffer
        // grows.
        self.buffer.consume(offset);
    }
    fn consume_noshift(&mut self, offset: usize) {
        self.consumed += offset;
        self.buffer.consume_noshift(offset);
    }
    fn consumed(&self) -> usize {
        self.consumed
    }
    fn refill(&mut self) -> Result<(), PcapError<&[u8]>> {
        self.buffer.shift();
        let space = self.buffer.space();
        // check if available space is empty, so we can distinguish
        // a read() returning 0 because of EOF or because we requested 0
        if space.is_empty() {
            return Ok(());
        }
        let sz = self.reader.read(space).or(Err(PcapError::ReadError))?;
        self.reader_exhausted = sz == 0;
        self.buffer.fill(sz);
        Ok(())
    }
    fn position(&self) -> usize {
        self.buffer.position()
    }
    fn grow(&mut self, new_size: usize) -> bool {
        self.buffer.grow(new_size)
    }
    fn data(&self) -> &[u8] {
        self.buffer.data()
    }
    fn reader_exhausted(&self) -> bool {
        self.reader_exhausted
    }
}
