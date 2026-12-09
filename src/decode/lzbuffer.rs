use crate::error;
use std::io;

pub trait LzBuffer<W>
where
    W: io::Write,
{
    fn len(&self) -> usize;

    /// Retrieve the last byte or return a default.
    fn last_or(&self, lit: u8) -> u8;

    /// Retrieve the n-th last byte.
    fn last_n(&self, dist: usize) -> error::Result<u8>;

    /// Append a literal.
    fn append_literal(&mut self, lit: u8) -> error::Result<()>;

    /// Fetch an LZ sequence (length, distance) from inside the buffer.
    fn append_lz(&mut self, len: usize, dist: usize) -> error::Result<()>;

    /// Get a reference to the output sink.
    #[cfg(feature = "stream")]
    fn get_output(&self) -> &W;

    /// Get a mutable reference to the output sink.
    #[cfg(feature = "stream")]
    fn get_output_mut(&mut self) -> &mut W;

    /// Consumes this buffer and flushes any data.
    fn finish(self) -> io::Result<W>;

    /// Consumes this buffer without flushing any data.
    #[cfg(feature = "stream")]
    fn into_output(self) -> W;
}

/// An accumulating buffer for LZ sequences.
pub struct LzAccumBuffer<W>
where
    W: io::Write,
{
    /// Output sink
    stream: W,
    /// Buffer
    buf: Vec<u8>,
    /// Maximum allowed match distance (the LZMA2 dictionary size used for
    /// acceptance parity with liblzma). Distances are 1-based here.
    dict_size: usize,
    /// Total number of bytes sent through the buffer
    len: usize,
}

impl<W> LzAccumBuffer<W>
where
    W: io::Write,
{
    pub fn from_stream(stream: W, dict_size: usize) -> Self {
        Self {
            stream,
            buf: Vec::new(),
            dict_size,
            len: 0,
        }
    }

    /// Append bytes.
    pub fn append_bytes(&mut self, buf: &[u8]) {
        self.buf.extend_from_slice(buf);
        self.len += buf.len();
    }

    /// Reserve capacity for at least `additional` more bytes in the
    /// accumulating buffer, avoiding repeated geometric reallocations while
    /// a chunk is decoded.
    #[inline]
    pub fn reserve_capacity(&mut self, additional: usize) {
        self.buf.reserve(additional);
    }

    /// Reset the internal dictionary.
    pub fn reset(&mut self) -> io::Result<()> {
        self.stream.write_all(self.buf.as_slice())?;
        self.buf.clear();
        self.len = 0;
        Ok(())
    }
}

impl<W> LzBuffer<W> for LzAccumBuffer<W>
where
    W: io::Write,
{
    #[inline]
    fn len(&self) -> usize {
        self.len
    }

    #[inline]
    fn last_or(&self, lit: u8) -> u8 {
        let buf_len = self.buf.len();
        if buf_len == 0 {
            lit
        } else {
            self.buf[buf_len - 1]
        }
    }

    #[inline]
    fn last_n(&self, dist: usize) -> error::Result<u8> {
        let buf_len = self.buf.len();
        if dist == 0 || dist > buf_len {
            return Err(error::Error::LzmaError(format!(
                "Match distance {} is beyond output size {}",
                dist, buf_len
            )));
        }
        if dist > self.dict_size {
            return Err(error::Error::LzmaError(format!(
                "Match distance {} is beyond dictionary size {}",
                dist, self.dict_size
            )));
        }

        Ok(self.buf[buf_len - dist])
    }

    #[inline]
    fn append_literal(&mut self, lit: u8) -> error::Result<()> {
        self.buf.push(lit);
        self.len += 1;
        Ok(())
    }

    #[inline]
    fn append_lz(&mut self, len: usize, dist: usize) -> error::Result<()> {
        lzma_debug!("LZ {{ len: {}, dist: {} }}", len, dist);
        let buf_len = self.buf.len();
        if dist == 0 || dist > buf_len {
            return Err(error::Error::LzmaError(format!(
                "LZ distance {} is beyond output size {}",
                dist, buf_len
            )));
        }
        if dist > self.dict_size {
            return Err(error::Error::LzmaError(format!(
                "LZ distance {} is beyond dictionary size {}",
                dist, self.dict_size
            )));
        }

        // Repeat the `dist` bytes immediately before the current end until
        // `len` bytes have been produced. Chunking at `dist` boundaries lets
        // us use `extend_from_within` (a memmove-style copy) instead of a
        // per-byte Rust loop; this is both faster and exactly equivalent
        // for overlapping copies (distance < length).
        let pattern_start = buf_len - dist;
        let mut remaining = len;
        while remaining > 0 {
            let take = remaining.min(dist);
            self.buf
                .extend_from_within(pattern_start..pattern_start + take);
            remaining -= take;
        }
        self.len += len;
        Ok(())
    }

    #[cfg(feature = "stream")]
    fn get_output(&self) -> &W {
        &self.stream
    }

    #[cfg(feature = "stream")]
    fn get_output_mut(&mut self) -> &mut W {
        &mut self.stream
    }

    fn finish(mut self) -> io::Result<W> {
        self.stream.write_all(self.buf.as_slice())?;
        self.stream.flush()?;
        Ok(self.stream)
    }

    #[cfg(feature = "stream")]
    fn into_output(self) -> W {
        self.stream
    }
}

/// A circular buffer for LZ sequences
pub struct LzCircularBuffer<W>
where
    W: io::Write,
{
    /// Output sink
    stream: W,
    /// Circular buffer
    buf: Vec<u8>,
    /// Length of the buffer
    dict_size: usize,
    /// Buffer memory limit
    memlimit: usize,
    /// Current position
    cursor: usize,
    /// Total number of bytes sent through the buffer
    len: usize,
}

impl<W> LzCircularBuffer<W>
where
    W: io::Write,
{
    pub fn from_stream(stream: W, dict_size: usize, memlimit: usize) -> Self {
        lzma_info!("Dict size in LZ buffer: {}", dict_size);
        Self {
            stream,
            buf: Vec::new(),
            dict_size,
            memlimit,
            cursor: 0,
            len: 0,
        }
    }

    fn get(&self, index: usize) -> u8 {
        *self.buf.get(index).unwrap_or(&0)
    }

    fn set(&mut self, index: usize, value: u8) -> error::Result<()> {
        let new_len = index + 1;

        if self.buf.len() < new_len {
            if new_len <= self.memlimit {
                self.buf.resize(new_len, 0);
            } else {
                return Err(error::Error::LzmaError(format!(
                    "exceeded memory limit of {}",
                    self.memlimit
                )));
            }
        }
        self.buf[index] = value;
        Ok(())
    }
}

impl<W> LzBuffer<W> for LzCircularBuffer<W>
where
    W: io::Write,
{
    fn len(&self) -> usize {
        self.len
    }

    fn last_or(&self, lit: u8) -> u8 {
        if self.len == 0 {
            lit
        } else {
            self.get((self.dict_size + self.cursor - 1) % self.dict_size)
        }
    }

    fn last_n(&self, dist: usize) -> error::Result<u8> {
        if dist > self.dict_size {
            return Err(error::Error::LzmaError(format!(
                "Match distance {} is beyond dictionary size {}",
                dist, self.dict_size
            )));
        }
        if dist > self.len {
            return Err(error::Error::LzmaError(format!(
                "Match distance {} is beyond output size {}",
                dist, self.len
            )));
        }

        let offset = (self.dict_size + self.cursor - dist) % self.dict_size;
        Ok(self.get(offset))
    }

    fn append_literal(&mut self, lit: u8) -> error::Result<()> {
        self.set(self.cursor, lit)?;
        self.cursor += 1;
        self.len += 1;

        // Flush the circular buffer to the output
        if self.cursor == self.dict_size {
            self.stream.write_all(self.buf.as_slice())?;
            self.cursor = 0;
        }

        Ok(())
    }

    fn append_lz(&mut self, len: usize, dist: usize) -> error::Result<()> {
        lzma_debug!("LZ {{ len: {}, dist: {} }}", len, dist);
        if dist > self.dict_size {
            return Err(error::Error::LzmaError(format!(
                "LZ distance {} is beyond dictionary size {}",
                dist, self.dict_size
            )));
        }
        if dist > self.len {
            return Err(error::Error::LzmaError(format!(
                "LZ distance {} is beyond output size {}",
                dist, self.len
            )));
        }

        let mut offset = (self.dict_size + self.cursor - dist) % self.dict_size;
        for _ in 0..len {
            let x = self.get(offset);
            self.append_literal(x)?;
            offset += 1;
            if offset == self.dict_size {
                offset = 0
            }
        }
        Ok(())
    }

    #[cfg(feature = "stream")]
    fn get_output(&self) -> &W {
        &self.stream
    }

    #[cfg(feature = "stream")]
    fn get_output_mut(&mut self) -> &mut W {
        &mut self.stream
    }

    fn finish(mut self) -> io::Result<W> {
        if self.cursor > 0 {
            self.stream.write_all(&self.buf[0..self.cursor])?;
        }
        self.stream.flush()?;
        Ok(self.stream)
    }

    #[cfg(feature = "stream")]
    fn into_output(self) -> W {
        self.stream
    }
}

#[cfg(test)]
mod test {
    use super::*;

    #[derive(Default)]
    struct ManuallyFlushedWriter {
        unflushed: Vec<u8>,
        flushed: Vec<u8>,
    }

    impl io::Write for ManuallyFlushedWriter {
        fn write(&mut self, buf: &[u8]) -> Result<usize, io::Error> {
            let len = buf.len();
            self.unflushed.extend_from_slice(buf);
            Ok(len)
        }

        fn flush(&mut self) -> Result<(), io::Error> {
            self.flushed.append(&mut self.unflushed);
            Ok(())
        }
    }

    #[test]
    fn finish_flushes_everything() {
        const MEM_LIMIT: usize = 8;
        const DICT_SIZE: usize = MEM_LIMIT;
        let stream = ManuallyFlushedWriter::default();
        let mut b = LzCircularBuffer::from_stream(stream, DICT_SIZE, MEM_LIMIT);
        for _ in 0..(DICT_SIZE * 4) {
            b.append_literal(5).unwrap();
        }
        let stream = b.finish().unwrap();
        assert!(stream.unflushed.is_empty());
    }
}
