use std::io::{self, Read, Seek, SeekFrom};
use std::marker::PhantomData;
use std::slice;

use byteorder::{LittleEndian, ReadBytesExt};

use crate::cabinet::{Cabinet, ReadSeek};
use crate::checksum::Checksum;
use crate::consts;
use crate::ctype::{CompressionType, Decompressor};
use crate::file::{FileEntries, FileEntry};

/// An iterator over the folder entries in a cabinet.
#[derive(Clone)]
pub struct FolderEntries<'a> {
    pub(crate) iter: slice::Iter<'a, FolderEntry>,
}

/// Metadata about one folder in a cabinet.
#[derive(Clone)]
pub struct FolderEntry {
    first_data_block_offset: u32,
    num_data_blocks: u16,
    compression_type: CompressionType,
    reserve_data: Vec<u8>,
    pub(crate) files: Vec<FileEntry>,
}

#[derive(Debug, Clone)]
pub(crate) struct DataBlockEntry {
    checksum: u32,
    compressed_size: u16,
    uncompressed_size: u16,
    reserve_data: Vec<u8>,
    data_offset: u64,
    cumulative_size: u64,
}

/// The parsed, validated layout of a folder's sequence of data blocks.
pub(crate) struct FolderPlan {
    pub(crate) blocks: Vec<DataBlockEntry>,
    pub(crate) total_uncompressed_size: u64,
}

/// A reader for reading decompressed data from a cabinet folder.
pub struct FolderReader<'a, R> {
    reader: &'a Cabinet<dyn ReadSeek + 'a>,
    num_data_blocks: usize,
    decompressor: Decompressor,
    /// The data blocks for this folder, with their headers already parsed and
    /// validated.  This always has `len() == num_data_blocks`.
    data_blocks: Vec<DataBlockEntry>,
    /// Total decompressed length of the folder's data blocks.
    total_uncompressed_size: u64,
    current_block_index: usize,
    current_block_data: Vec<u8>,
    current_offset_within_block: usize,
    current_offset_within_folder: u64,
    _p: PhantomData<R>,
}

impl<'a> Iterator for FolderEntries<'a> {
    type Item = &'a FolderEntry;

    fn next(&mut self) -> Option<Self::Item> {
        self.iter.next()
    }

    fn size_hint(&self) -> (usize, Option<usize>) {
        self.iter.size_hint()
    }
}

impl<'a> ExactSizeIterator for FolderEntries<'a> {}

impl FolderEntry {
    /// Returns the scheme used to compress this folder's data.
    pub fn compression_type(&self) -> CompressionType {
        self.compression_type
    }

    /// Returns the number of data blocks used to store this folder's data.
    pub fn num_data_blocks(&self) -> u16 {
        self.num_data_blocks
    }

    /// Returns the application-defined reserve data for this folder.
    pub fn reserve_data(&self) -> &[u8] {
        &self.reserve_data
    }

    /// Returns an iterator over the file entries in this folder.
    pub fn file_entries(&self) -> FileEntries<'_> {
        FileEntries { iter: self.files.iter() }
    }
}

impl<'a, R: Read + Seek> FolderReader<'a, R> {
    pub(crate) fn new(
        reader: &'a Cabinet<dyn ReadSeek + 'a>,
        entry: &FolderEntry,
        data_reserve_size: u8,
        cabinet_len: u64,
    ) -> io::Result<FolderReader<'a, R>> {
        let plan = parse_folder_plan(
            &reader.inner,
            entry,
            data_reserve_size as usize,
            cabinet_len,
        )?;
        validate_file_ranges(entry, &plan)?;

        let num_data_blocks = entry.num_data_blocks as usize;
        let decompressor = entry.compression_type.into_decompressor()?;
        let mut folder_reader = FolderReader {
            reader,
            num_data_blocks,
            decompressor,
            data_blocks: plan.blocks,
            total_uncompressed_size: plan.total_uncompressed_size,
            current_block_index: 0,
            current_block_data: Vec::new(),
            current_offset_within_block: 0,
            current_offset_within_folder: 0,
            _p: PhantomData,
        };
        folder_reader.load_block()?;
        Ok(folder_reader)
    }

    /// Advances the reader within the folder's decompressed stream to
    /// `new_offset`. Blocks are only decompressed when seeking *forwards*;
    /// seeking to an earlier offset restarts decompression from the beginning
    /// of the folder.
    pub fn seek_to_uncompressed_offset(
        &mut self,
        new_offset: u64,
    ) -> io::Result<()> {
        if new_offset > self.total_uncompressed_size {
            invalid_data!(
                "Seek offset {} is outside the folder's {} bytes of \
                 uncompressed data",
                new_offset,
                self.total_uncompressed_size
            );
        }
        if new_offset < self.current_block_start() {
            self.rewind()?;
        }
        if new_offset > 0 {
            // TODO: If folder is uncompressed, we should just jump straight to
            // the correct block without "decompressing" those in between.
            while self.current_block_index < self.num_data_blocks
                && self.data_blocks[self.current_block_index].cumulative_size
                    < new_offset
            {
                self.current_block_index += 1;
                self.load_block()?;
            }
        }
        let block_start = self.current_block_start();
        if new_offset < block_start {
            invalid_data!(
                "Internal error: offset {} is before the start of block {}",
                new_offset,
                self.current_block_index
            );
        }
        let within_block = new_offset - block_start;
        if within_block > self.current_block_data.len() as u64 {
            invalid_data!(
                "Offset {} lands at byte {} of data block {}, which only \
                 has {} decompressed bytes",
                new_offset,
                within_block,
                self.current_block_index,
                self.current_block_data.len()
            );
        }
        self.current_offset_within_block = within_block as usize;
        self.current_offset_within_folder = new_offset;
        Ok(())
    }

    fn current_block_start(&self) -> u64 {
        if self.current_block_index == 0 {
            0
        } else {
            self.data_blocks[self.current_block_index - 1].cumulative_size
        }
    }

    fn rewind(&mut self) -> io::Result<()> {
        self.current_offset_within_block = 0;
        self.current_offset_within_folder = 0;
        if self.current_block_index != 0 {
            self.current_block_index = 0;
            self.decompressor.reset();
            self.load_block()?;
        }
        Ok(())
    }

    fn load_block(&mut self) -> io::Result<()> {
        if self.current_block_index >= self.num_data_blocks {
            self.current_block_data = Vec::new();
            return Ok(());
        }
        let block = &self.data_blocks[self.current_block_index];
        let reader = &mut &self.reader.inner;
        reader.seek(SeekFrom::Start(block.data_offset))?;
        let mut compressed_data = vec![0u8; block.compressed_size as usize];
        reader.read_exact(&mut compressed_data)?;
        if block.checksum != 0 {
            let mut checksum = Checksum::new();
            checksum.update(&block.reserve_data);
            checksum.update(&compressed_data);
            let actual_checksum = checksum.value()
                ^ ((block.compressed_size as u32)
                    | ((block.uncompressed_size as u32) << 16));
            if actual_checksum != block.checksum {
                invalid_data!(
                    "Checksum error in data block {} \
                     (expected {:08x}, actual {:08x})",
                    self.current_block_index,
                    block.checksum,
                    actual_checksum
                );
            }
        }
        let decompressed = self
            .decompressor
            .decompress(compressed_data, block.uncompressed_size as usize)?;
        if decompressed.len() != block.uncompressed_size as usize {
            invalid_data!(
                "Data block {} decompressed to {} bytes but its header \
                 declares {} uncompressed bytes",
                self.current_block_index,
                decompressed.len(),
                block.uncompressed_size
            );
        }
        self.current_block_data = decompressed;
        Ok(())
    }
}

impl<'a, R: Read + Seek + 'a> Read for FolderReader<'a, R> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        if buf.is_empty() {
            return Ok(0);
        }
        loop {
            if self.current_block_index >= self.num_data_blocks {
                return Ok(0);
            }
            if self.current_offset_within_block
                >= self.current_block_data.len()
            {
                self.current_block_index += 1;
                self.current_offset_within_block = 0;
                self.load_block()?;
                continue;
            }
            let offset = self.current_offset_within_block;
            let block_len = self.current_block_data.len();
            let max_bytes = buf.len().min(block_len - offset);
            if max_bytes == 0 {
                return Ok(0);
            }
            // Account the bytes actually delivered against the cabinet-wide
            // output bound before copying them into the caller's buffer.
            self.reader.inner.output_budget.reserve(max_bytes as u64)?;
            buf[..max_bytes].copy_from_slice(
                &self.current_block_data[offset..offset + max_bytes],
            );
            self.current_offset_within_block += max_bytes;
            self.current_offset_within_folder += max_bytes as u64;
            return Ok(max_bytes);
        }
    }
}

/// Parse and validate the headers of every data block in a folder.
///
/// Data blocks for a folder are stored contiguously on disk: block `i`'s
/// header starts at `first_data_block_offset` (for block 0) or immediately
/// after the preceding block's data, i.e. at
/// `previous.data_offset + previous.compressed_size`.
fn parse_folder_plan<R: ReadSeek>(
    mut reader: R,
    entry: &FolderEntry,
    data_reserve_size: usize,
    cabinet_len: u64,
) -> io::Result<FolderPlan> {
    let num_blocks = entry.num_data_blocks as usize;
    let mut blocks = Vec::with_capacity(num_blocks);
    let mut cumulative_size = 0u64;
    let mut next_header_offset = entry.first_data_block_offset as u64;
    for index in 0..num_blocks {
        reader.seek(SeekFrom::Start(next_header_offset))?;
        let block = parse_block_entry(
            &mut reader,
            cumulative_size,
            data_reserve_size,
        )?;
        if block.uncompressed_size as usize
            > consts::MAX_DATA_BLOCK_UNCOMPRESSED_SIZE
        {
            invalid_data!(
                "Data block {} declares {} uncompressed bytes, which exceeds \
                 the maximum of {} bytes per block",
                index,
                block.uncompressed_size,
                consts::MAX_DATA_BLOCK_UNCOMPRESSED_SIZE
            );
        }
        if entry.compression_type == CompressionType::None
            && block.compressed_size != block.uncompressed_size
        {
            invalid_data!(
                "Uncompressed data block {} declares {} compressed bytes \
                 but {} uncompressed bytes",
                index,
                block.compressed_size,
                block.uncompressed_size
            );
        }
        let data_end = block
            .data_offset
            .checked_add(block.compressed_size as u64)
            .ok_or_else(|| {
                io::Error::new(
                    io::ErrorKind::InvalidData,
                    "Data block offset overflow",
                )
            })?;
        if data_end > cabinet_len {
            invalid_data!(
                "Data block {} ({} compressed bytes at file offset {}) \
                 extends past the end of the {}-byte cabinet",
                index,
                block.compressed_size,
                block.data_offset,
                cabinet_len
            );
        }
        cumulative_size = block.cumulative_size;
        next_header_offset = data_end;
        blocks.push(block);
    }
    Ok(FolderPlan { blocks, total_uncompressed_size: cumulative_size })
}

/// Validate that every file entry's declared range lies within its folder's
/// decompressed data stream and that no two non-empty entries share a range.
/// Zero-length entries may freely share an offset with each other (or with a
/// non-empty entry).
fn validate_file_ranges(
    entry: &FolderEntry,
    plan: &FolderPlan,
) -> io::Result<()> {
    let total = plan.total_uncompressed_size;
    for file in &entry.files {
        let start = file.uncompressed_offset as u64;
        let size = file.uncompressed_size() as u64;
        let end = start.checked_add(size).ok_or_else(|| {
            io::Error::new(
                io::ErrorKind::InvalidData,
                "File offset/size overflow",
            )
        })?;
        if end > total {
            invalid_data!(
                "File {:?} (offset {}, size {}) range [{}, {}) falls \
                 outside its folder's {} bytes of uncompressed data",
                file.name(),
                start,
                size,
                start,
                end,
                total
            );
        }
    }

    let mut non_empty: Vec<usize> = (0..entry.files.len())
        .filter(|&i| entry.files[i].uncompressed_size() > 0)
        .collect();
    non_empty.sort_by_key(|&i| entry.files[i].uncompressed_offset as u64);
    for pair in non_empty.windows(2) {
        let previous = &entry.files[pair[0]];
        let current = &entry.files[pair[1]];
        let previous_end = previous.uncompressed_offset as u64
            + previous.uncompressed_size() as u64;
        let current_start = current.uncompressed_offset as u64;
        if current_start < previous_end {
            invalid_data!(
                "Files {:?} and {:?} occupy overlapping ranges of the same \
                 folder's data (ranges ending at {} and starting at {})",
                previous.name(),
                current.name(),
                previous_end,
                current_start
            );
        }
    }
    Ok(())
}

pub(crate) fn parse_folder_entry<R: Read>(
    mut reader: R,
    reserve_size: usize,
) -> io::Result<FolderEntry> {
    let first_data_offset = reader.read_u32::<LittleEndian>()?;
    let num_data_blocks = reader.read_u16::<LittleEndian>()?;
    let compression_bits = reader.read_u16::<LittleEndian>()?;
    let compression_type = CompressionType::from_bitfield(compression_bits)?;
    let mut folder_reserve_data = vec![0u8; reserve_size];
    if reserve_size > 0 {
        reader.read_exact(&mut folder_reserve_data)?;
    }
    let entry = FolderEntry {
        first_data_block_offset: first_data_offset,
        num_data_blocks,
        compression_type,
        reserve_data: folder_reserve_data,
        files: vec![],
    };
    Ok(entry)
}

/// Parse a data block entry from a reader.
///
/// The reader must be positioned at the start of the data block,
/// which is either at the start first data block or immediately after
/// the previous data block, i.e. at position
/// `previous_data_block.data_offset + previous_data_block.compressed_size`.
///
/// Once this function returns, the reader will be positioned at the current
/// block's `data_offset`.
fn parse_block_entry<R: ReadSeek>(
    mut reader: R,
    cumulative_size: u64,
    data_reserve_size: usize,
) -> io::Result<DataBlockEntry> {
    let checksum = reader.read_u32::<LittleEndian>()?;
    let compressed_size = reader.read_u16::<LittleEndian>()?;
    let uncompressed_size = reader.read_u16::<LittleEndian>()?;
    let mut reserve_data = vec![0u8; data_reserve_size];
    reader.read_exact(&mut reserve_data)?;
    let data_offset = reader.stream_position()?;
    let cumulative_size = cumulative_size + uncompressed_size as u64;

    Ok(DataBlockEntry {
        checksum,
        compressed_size,
        uncompressed_size,
        reserve_data,
        cumulative_size,
        data_offset,
    })
}
