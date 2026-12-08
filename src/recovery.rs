//! Crash recovery for the commit log.
//!
//! A crash (`kill -9`, power loss) or externally damaged tail can leave the
//! active segment with a partially written message, trailing garbage or zero
//! bytes, and the index can contain entries that point past the valid data or
//! miss entries that are still present in the segment. A roll that crashes
//! between creating the new segment/index and writing the first message can
//! additionally leave an empty or header-only segment pair (or a segment with
//! no index at all).
//!
//! Recovery treats the segment file as the source of truth: it scans the
//! segment from the magic header forward and keeps the longest prefix that
//! consists of complete frames whose offset is exactly the next expected
//! offset and whose CRC32C matches. Everything after that prefix is discarded
//! (the file is truncated), and the index is reconciled with the recovered
//! frames. The on-disk formats are unchanged.

use byteorder::{ByteOrder, LittleEndian};
use crc32c::crc32c;
use memmap2::Mmap;
use std::{
    fs::{self, OpenOptions},
    io,
    path::{Path, PathBuf},
};

use crate::{
    index::{Index, IndexBuf, INDEX_ENTRY_BYTES, INDEX_FILE_NAME_EXTENSION},
    message::HEADER_SIZE,
    segment::VERSION_1_MAGIC,
};

/// One recovered message frame within a segment.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RecoveredMessage {
    /// Absolute log offset stored in the frame header.
    pub offset: u64,
    /// Byte position of the frame start within the segment file.
    pub position: u32,
}

/// Result of scanning a single segment file.
#[derive(Debug)]
pub struct ScannedSegment {
    /// Segment file path.
    pub path: PathBuf,
    /// File length observed before repair.
    pub file_len: u64,
    /// Whether the two version magic bytes are present and correct.
    pub magic_ok: bool,
    /// Byte offset immediately after the last valid frame (the truncation
    /// point for a damaged tail).
    pub valid_end: u64,
    /// Valid messages in offset order.
    pub messages: Vec<RecoveredMessage>,
}

/// Scans a segment file and returns its valid prefix. The scan is a sequential
/// read-only memory map, so large healthy segments are scanned with no
/// per-message syscalls.
pub fn scan_segment(path: &Path, base: u64) -> io::Result<ScannedSegment> {
    let file = fs::File::open(path)?;
    let file_len = file.metadata()?.len();
    let mmap = unsafe { Mmap::map(&file)? };

    let magic_ok = file_len >= VERSION_1_MAGIC.len() as u64
        && mmap[0..VERSION_1_MAGIC.len()] == VERSION_1_MAGIC[..];

    let mut messages = Vec::new();
    let mut pos: usize = VERSION_1_MAGIC.len();
    // The magic occupies the first two bytes; even if the magic itself was
    // damaged the frame stream still starts at byte 2 and is validated below.
    let mut valid_end: u64 = VERSION_1_MAGIC.len() as u64;

    while pos + HEADER_SIZE <= mmap.len() {
        let header = &mmap[pos..pos + HEADER_SIZE];
        let offset = LittleEndian::read_u64(&header[0..8]);
        let body_size = LittleEndian::read_u32(&header[8..12]) as usize;
        let stored_hash = LittleEndian::read_u32(&header[12..16]);
        let meta_size = LittleEndian::read_u16(&header[18..20]) as usize;

        let frame_end = pos + HEADER_SIZE + body_size;

        // A truncated frame (torn write / cut file) ends the valid prefix.
        if frame_end > mmap.len() {
            break;
        }
        // The metadata length must fit inside the declared body.
        if meta_size > body_size {
            break;
        }
        // Offsets within a segment are dense and start at the file base. A
        // mismatch means we have run into garbage, a zero patch or a foreign
        // frame: stop rather than trusting anything beyond.
        let expected_offset = base + messages.len() as u64;
        if offset != expected_offset {
            break;
        }
        // Verify the CRC over metadata + payload (everything after the header).
        let body = &mmap[pos + HEADER_SIZE..frame_end];
        if crc32c(body) != stored_hash {
            break;
        }

        messages.push(RecoveredMessage {
            offset,
            position: pos as u32,
        });
        pos = frame_end;
        valid_end = pos as u64;
    }

    Ok(ScannedSegment {
        path: path.to_path_buf(),
        file_len,
        magic_ok,
        valid_end,
        messages,
    })
}

/// Repairs a segment file: truncates any damaged tail to the valid prefix and
/// restores the version magic when it is missing or corrupt.
pub fn repair_segment(scan: &ScannedSegment) -> io::Result<()> {
    use std::os::unix::fs::FileExt;

    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .open(&scan.path)?;

    if scan.valid_end < scan.file_len {
        file.set_len(scan.valid_end)?;
    }

    let mut magic = [0u8; 2];
    let read = file.read_at(&mut magic, 0)?;
    if read < VERSION_1_MAGIC.len() || magic != VERSION_1_MAGIC {
        // Writing the magic at offset 0 also extends a zero-length file to a
        // valid header-only segment.
        file.write_at(&VERSION_1_MAGIC, 0)?;
    }

    file.sync_all()?;
    Ok(())
}

/// Returns true when an index file already contains exactly the recovered
/// prefix entries (relative offset == slot, file position matches) and has no
/// non-zero entries beyond that prefix. This is the shape of a healthy active
/// index with zero-padded preallocation (or an exact-length recovered one).
pub fn active_index_intact(path: &Path, base: u64, messages: &[RecoveredMessage]) -> bool {
    let Ok(data) = fs::read(path) else {
        return false;
    };
    if data.len() % INDEX_ENTRY_BYTES != 0 {
        return false;
    }
    let n = messages.len();
    if data.len() < n * INDEX_ENTRY_BYTES {
        return false;
    }
    for (i, msg) in messages.iter().enumerate() {
        let start = i * INDEX_ENTRY_BYTES;
        let rel = LittleEndian::read_u32(&data[start..start + 4]) as u64;
        let pos = LittleEndian::read_u32(&data[start + 4..start + 8]);
        if rel != msg.offset - base || pos != msg.position {
            return false;
        }
    }
    // Stale entries after the recovered prefix (e.g. an index that recorded
    // messages the segment no longer contains) disqualify the file.
    if data[n * INDEX_ENTRY_BYTES..]
        .chunks(INDEX_ENTRY_BYTES)
        .any(|entry| entry.iter().any(|&b| b != 0))
    {
        return false;
    }
    true
}

/// Returns true when a closed (finalized) index file is exactly the sequence
/// of recovered entries: same length and identical bytes.
pub fn closed_index_intact(path: &Path, base: u64, messages: &[RecoveredMessage]) -> bool {
    let Ok(data) = fs::read(path) else {
        return false;
    };
    let n = messages.len();
    if data.len() != n * INDEX_ENTRY_BYTES {
        return false;
    }
    for (i, msg) in messages.iter().enumerate() {
        let start = i * INDEX_ENTRY_BYTES;
        let rel = LittleEndian::read_u32(&data[start..start + 4]) as u64;
        let pos = LittleEndian::read_u32(&data[start + 4..start + 8]);
        if rel != msg.offset - base || pos != msg.position {
            return false;
        }
    }
    true
}

/// Rebuilds an index file from recovered segment messages using the unchanged
/// on-disk entry format.
///
/// `file_bytes` is the initial mapped size hint for a writable active index;
/// for a closed index it is the exact entry bytes (the index is then
/// finalized/read-only and truncated to its real length).
pub fn rebuild_index(
    log_dir: &Path,
    base: u64,
    messages: &[RecoveredMessage],
    file_bytes: usize,
    readonly: bool,
) -> io::Result<Index> {
    let path = index_path(log_dir, base);
    // Index::new uses create_new, so remove a stale/damaged file first.
    let _ = fs::remove_file(&path);

    // Start with enough mapped space for every recovered entry so the single
    // bulk append below does not have to grow the mapping repeatedly; the
    // hint is only the initial file size and later appends resize as usual.
    let initial_bytes = file_bytes.max(messages.len() * INDEX_ENTRY_BYTES);
    let mut index = Index::new(log_dir, base, initial_bytes.max(INDEX_ENTRY_BYTES))?;
    let mut buf = IndexBuf::new(messages.len(), base);
    for msg in messages {
        buf.push(msg.offset, msg.position);
    }
    index.append(buf)?;
    index.flush_sync()?;
    if readonly {
        index.set_readonly()?;
    }
    Ok(index)
}

/// Builds the canonical index path for a segment base.
pub fn index_path(log_dir: &Path, base: u64) -> PathBuf {
    let mut path = PathBuf::new();
    path.push(log_dir);
    path.push(format!("{:020}", base));
    path.set_extension(INDEX_FILE_NAME_EXTENSION);
    path
}

/// Best-effort fsync of a directory so file creation/deletion repairs survive
/// a power loss. Failures are ignored: the segment scan remains the recovery
/// source of truth on the next open.
pub fn sync_dir(log_dir: &Path) {
    if let Ok(dir) = fs::File::open(log_dir) {
        let _ = dir.sync_all();
    }
}
