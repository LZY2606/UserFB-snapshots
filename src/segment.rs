use super::{reader::*, *};
use crate::message::{serialize as serialize_message, HEADER_SIZE};
use std::{
    cell::RefCell,
    fs::{self, File, OpenOptions},
    io::{self, Write},
    os::unix::fs::FileExt,
    path::{Path, PathBuf},
};

/// Number of bytes contained in the base name of the file.
pub static SEGMENT_FILE_NAME_LEN: usize = 20;
/// File extension for the segment file.
pub static SEGMENT_FILE_NAME_EXTENSION: &str = "log";

/// Magic that appears in the header of the segment for version 1.
///
/// There are a couple reasons for the magic. The primary reason is
/// to allow versioning, when the time comes. The second is to remove
/// the possibility of a 0 offset within the index. This helps to identity
/// the start of new index entries.
pub static VERSION_1_MAGIC: [u8; 2] = [0xff, 0xff];

/// Target size of the coalescing write buffer used by the single-message
/// append path. Small messages are copied into this buffer and written to the
/// segment file in large chunks instead of issuing one `write` syscall per
/// message. The buffer is also written out before reads, truncation, rollover
/// and explicit flushes so the on-disk view stays coherent.
const PENDING_FLUSH_BYTES: usize = 64 * 1024;

#[derive(Debug)]
pub enum SegmentAppendError {
    LogFull,
    IoError(io::Error),
}

impl From<io::Error> for SegmentAppendError {
    #[inline]
    fn from(e: io::Error) -> SegmentAppendError {
        SegmentAppendError::IoError(e)
    }
}

pub struct AppendMetadata {
    pub starting_position: usize,
}

/// A segment is a portion of the commit log. Segments are append-only logs
/// written until the maximum size is reached.
pub struct Segment {
    /// File descriptor
    file: File,

    /// Path to the file
    path: PathBuf,

    /// Base offset of the log
    base_offset: u64,

    /// current file position for the write (logical end of the stream,
    /// including bytes still held in `pending`)
    write_pos: usize,

    /// Maximum number of bytes permitted to be appended to the log
    max_bytes: usize,

    /// Coalesced frame bytes not yet written to `file`. The buffer is behind
    /// a `RefCell` so `read_slice` (which takes `&self`) can push pending
    /// bytes to the file before reading through the descriptor.
    pending: RefCell<Vec<u8>>,
}

impl Segment {
    pub fn new<P>(log_dir: P, base_offset: u64, max_bytes: usize) -> io::Result<Segment>
    where
        P: AsRef<Path>,
    {
        let log_path = {
            // the log is of the form BASE_OFFSET.log
            let mut path_buf = PathBuf::new();
            path_buf.push(&log_dir);
            path_buf.push(format!("{:020}", base_offset));
            path_buf.set_extension(SEGMENT_FILE_NAME_EXTENSION);
            path_buf
        };

        let mut f = OpenOptions::new()
            .read(true)
            .create_new(true)
            .append(true)
            .open(&log_path)?;

        // add the magic
        f.write_all(&VERSION_1_MAGIC)?;

        Ok(Segment {
            file: f,
            path: log_path,
            base_offset,
            write_pos: 2,
            max_bytes,
            pending: RefCell::new(Vec::new()),
        })
    }

    pub fn open<P>(seg_path: P, max_bytes: usize) -> io::Result<Segment>
    where
        P: AsRef<Path>,
    {
        let seg_file = OpenOptions::new()
            .read(true)
            .write(true)
            .append(true)
            .open(&seg_path)?;

        let filename = seg_path.as_ref().file_name().unwrap().to_str().unwrap();
        let base_offset = match (&filename[0..SEGMENT_FILE_NAME_LEN]).parse::<u64>() {
            Ok(v) => v,
            Err(_) => {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidData,
                    "Segment file name does not parse as u64",
                ));
            }
        };

        let meta = seg_file.metadata()?;

        // check the magic
        {
            let mut bytes = [0u8; 2];
            let size = seg_file.read_at(&mut bytes, 0)?;
            if size < 2 || bytes != VERSION_1_MAGIC {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidData,
                    format!(
                        "Segment file {} does not contain Version 1 \
                         magic",
                        filename
                    ),
                ));
            }
        }

        info!("Opened segment {}", filename);

        Ok(Segment {
            file: seg_file,
            path: seg_path.as_ref().to_path_buf(),
            write_pos: meta.len() as usize,
            base_offset,
            max_bytes,
            pending: RefCell::new(Vec::new()),
        })
    }

    pub fn size(&self) -> usize {
        self.write_pos
    }

    #[inline]
    pub fn starting_offset(&self) -> u64 {
        self.base_offset
    }

    pub fn append<T: MessageSet>(
        &mut self,
        payload: &T,
    ) -> Result<AppendMetadata, SegmentAppendError> {
        // ensure we have the capacity
        let payload_len = payload.bytes().len();
        if payload_len + self.write_pos > self.max_bytes {
            return Err(SegmentAppendError::LogFull);
        }

        // Flush coalesced single-message frames first so the directly written
        // batch lands after them in the file (and in logical offset order).
        self.flush_pending()?;

        let meta = AppendMetadata {
            starting_position: self.write_pos,
        };

        self.file.write_all(payload.bytes())?;
        self.write_pos += payload_len;
        Ok(meta)
    }

    /// Appends a single already-offset-assigned message frame using the
    /// coalescing write buffer. The frame is encoded with the same on-disk
    /// format as [`MessageBuf::push`] followed by offset assignment, so the
    /// resulting bytes are identical.
    pub fn append_message(
        &mut self,
        offset: u64,
        payload: &[u8],
    ) -> Result<AppendMetadata, SegmentAppendError> {
        let frame_len = HEADER_SIZE + payload.len();
        if frame_len + self.write_pos > self.max_bytes {
            return Err(SegmentAppendError::LogFull);
        }

        let meta = AppendMetadata {
            starting_position: self.write_pos,
        };

        {
            let mut pending = self.pending.borrow_mut();
            pending.reserve(frame_len);
            let empty_meta: [u8; 0] = [];
            // Serialization into a growing Vec cannot fail for empty metadata.
            serialize_message(&mut *pending, offset, &empty_meta, payload)
                .expect("serializing a message into a Vec cannot fail");
        }
        self.write_pos += frame_len;

        // Batch the actual file writes: only issue a write syscall once the
        // coalescing buffer reaches its target size.
        if self.pending.borrow().len() >= PENDING_FLUSH_BYTES {
            self.flush_pending()?;
        }

        Ok(meta)
    }

    /// Writes all coalesced frames to the segment file and clears the buffer.
    /// This does not fsync; callers that need durability use [`Segment::flush_sync`].
    pub fn flush_pending(&self) -> io::Result<()> {
        let mut pending = self.pending.borrow_mut();
        if !pending.is_empty() {
            // `&File` implements `Write`, allowing the flush through `&self`
            // from the read path.
            let mut file = &self.file;
            file.write_all(&pending[..])?;
            pending.clear();
        }
        Ok(())
    }

    pub fn flush_sync(&mut self) -> io::Result<()> {
        self.flush_pending()?;
        // Persist the segment bytes (a plain `File::flush` is a no-op).
        self.file.sync_all()
    }

    pub fn read_slice<T: LogSliceReader>(
        &self,
        reader: &mut T,
        file_pos: u32,
        bytes: u32,
    ) -> Result<T::Result, MessageError> {
        // Make coalesced-but-not-yet-written frames visible to the descriptor
        // read before delegating to the reader.
        self.flush_pending()?;
        reader.read_from(&self.file, file_pos, bytes as usize)
    }

    /// Removes the segment file.
    pub fn remove(self) -> io::Result<()> {
        let path = self.path.clone();
        drop(self);

        info!("Removing segment file {}", path.display());
        fs::remove_file(path)
    }

    /// Truncates the segment file to desired length. Other methods should
    /// ensure that the truncation is at the message boundary.
    pub fn truncate(&mut self, length: u32) -> io::Result<()> {
        // Persist coalesced frames first so the file length matches the logical
        // stream before shrinking to the boundary.
        self.flush_pending()?;
        self.file.set_len(u64::from(length))?;
        self.write_pos = length as usize;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::{
        super::{message::set_offsets, testutil::*},
        *,
    };
    use std::{fs, path::PathBuf};

    #[test]
    pub fn log_append() {
        let path = TestDir::new();
        let mut f = Segment::new(path, 0, 1024).unwrap();

        {
            let mut buf = MessageBuf::default();
            buf.push("12345").unwrap();
            let meta = f.append(&mut buf).unwrap();
            assert_eq!(2, meta.starting_position);
        }

        {
            let mut buf = MessageBuf::default();
            buf.push("66666").unwrap();
            buf.push("77777").unwrap();
            let meta = f.append(&mut buf).unwrap();
            assert_eq!(27, meta.starting_position);

            let mut it = buf.iter();
            let p0 = it.next().unwrap();
            assert_eq!(p0.total_bytes(), 25);

            let p1 = it.next().unwrap();
            assert_eq!(p1.total_bytes(), 25);
        }

        f.flush_sync().unwrap();
    }

    #[test]
    pub fn log_open() {
        let log_dir = TestDir::new();

        {
            let mut f = Segment::new(&log_dir, 0, 1024).unwrap();
            let mut buf = MessageBuf::default();
            buf.push("12345").unwrap();
            buf.push("66666").unwrap();
            f.append(&mut buf).unwrap();
            f.flush_sync().unwrap();
        }

        // open it
        {
            let mut path_buf = PathBuf::new();
            path_buf.push(&log_dir);
            path_buf.push(format!("{:020}", 0));
            path_buf.set_extension(SEGMENT_FILE_NAME_EXTENSION);

            let res = Segment::open(&path_buf, 1024);
            assert!(res.is_ok(), "Err {:?}", res.err());

            let f = res.unwrap();
            assert_eq!(0, f.starting_offset());
        }
    }

    #[test]
    pub fn log_read() {
        let log_dir = TestDir::new();
        let mut f = Segment::new(&log_dir, 0, 1024).unwrap();

        {
            let mut buf = MessageBuf::default();
            buf.push("0123456789").unwrap();
            buf.push("aaaaaaaaaa").unwrap();
            buf.push("abc").unwrap();
            set_offsets(&mut buf, 0);
            f.append(&mut buf).unwrap();
        }

        let mut reader = MessageBufReader;
        let msgs = f.read_slice(&mut reader, 2, 83).unwrap();
        assert_eq!(3, msgs.len());

        for (i, m) in msgs.iter().enumerate() {
            assert_eq!(i as u64, m.offset());
        }
    }

    #[test]
    pub fn log_read_with_size_limit() {
        let log_dir = TestDir::new();
        let mut f = Segment::new(&log_dir, 0, 1024).unwrap();

        let mut buf = MessageBuf::default();
        buf.push("0123456789").unwrap();
        buf.push("aaaaaaaaaa").unwrap();
        buf.push("abc").unwrap();
        set_offsets(&mut buf, 0);
        let meta = f.append(&mut buf).unwrap();

        let second_msg_start = {
            let mut it = buf.iter();
            let mut pos = meta.starting_position;
            pos += it.next().unwrap().total_bytes();
            pos
        };

        // byte max contains message 0
        let mut reader = MessageBufReader;
        let msgs = f
            .read_slice(&mut reader, 2, second_msg_start as u32 - 2)
            .unwrap();

        assert_eq!(1, msgs.len());
    }

    #[test]
    pub fn log_read_from_write() {
        let log_dir = TestDir::new();
        let mut f = Segment::new(&log_dir, 0, 1024).unwrap();

        {
            let mut buf = MessageBuf::default();
            buf.push("0123456789").unwrap();
            buf.push("aaaaaaaaaa").unwrap();
            buf.push("abc").unwrap();
            set_offsets(&mut buf, 0);
            f.append(&mut buf).unwrap();
        }

        let mut reader = MessageBufReader;
        let msgs = f.read_slice(&mut reader, 2, 83).unwrap();
        assert_eq!(3, msgs.len());

        {
            let mut buf = MessageBuf::default();
            buf.push("foo").unwrap();
            set_offsets(&mut buf, 3);
            f.append(&mut buf).unwrap();
        }

        let msgs = f.read_slice(&mut reader, 2, 106).unwrap();
        assert_eq!(4, msgs.len());

        for (i, m) in msgs.iter().enumerate() {
            assert_eq!(i as u64, m.offset());
        }
    }

    #[test]
    pub fn log_remove() {
        let log_dir = TestDir::new();
        let f = Segment::new(&log_dir, 0, 1024).unwrap();

        let seg_exists = fs::read_dir(&log_dir)
            .unwrap()
            .find(|entry| {
                let path = entry.as_ref().unwrap().path();
                path.file_name().unwrap() == "00000000000000000000.log"
            })
            .is_some();
        assert!(seg_exists, "Segment file does not exist?");

        f.remove().unwrap();

        let seg_exists = fs::read_dir(&log_dir)
            .unwrap()
            .find(|entry| {
                let path = entry.as_ref().unwrap().path();
                path.file_name().unwrap() == "00000000000000000000.log"
            })
            .is_some();
        assert!(!seg_exists, "Segment file should have been removed");
    }

    #[test]
    pub fn log_truncate() {
        let log_dir = TestDir::new();
        let mut f = Segment::new(&log_dir, 0, 1024).unwrap();

        let mut buf = MessageBuf::default();
        buf.push("0123456789").unwrap();
        buf.push("aaaaaaaaaa").unwrap();
        buf.push("abc").unwrap();
        set_offsets(&mut buf, 0);
        let meta = f.append(&mut buf).unwrap();

        let mut reader = MessageBufReader;
        let msg_buf = f
            .read_slice(&mut reader, 2, f.size() as u32 - 2)
            .expect("Read after first append failed");
        assert_eq!(3, msg_buf.len());

        // find the second message starting point position in the segment
        let second_msg_start = {
            let mut it = buf.iter();
            let mut pos = meta.starting_position;
            pos += it.next().unwrap().total_bytes();
            pos
        };

        // truncate to first message
        f.truncate(second_msg_start as u32).unwrap();

        assert_eq!(second_msg_start, f.size());

        let size = fs::metadata(&f.path).unwrap().len();
        assert_eq!(second_msg_start as u64, size);

        let meta2 = {
            let mut buf = MessageBuf::default();
            buf.push("zzzzzzzzzz").unwrap();
            set_offsets(&mut buf, 1);
            f.append(&mut buf).unwrap()
        };
        assert_eq!(second_msg_start, meta2.starting_position);

        let size = fs::metadata(&f.path).unwrap().len();
        assert_eq!(f.size() as u64, size);

        // read the log
        let mut reader = MessageBufReader;
        let msg_buf = f
            .read_slice(&mut reader, 2, f.size() as u32 - 2)
            .expect("Read after second append failed");
        assert_eq!(2, msg_buf.len());
    }
}
