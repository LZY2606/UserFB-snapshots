use crate::io::write_signature::WriteSignature;

pub struct WriteBuffer<'a> {
    pub buffer: &'a mut [u8],
    pub index: usize,
    /// Set when a write went out of bounds. Sticky: once set, the buffer is
    /// considered poisoned and the coding process must be aborted by the
    /// caller (checked at the end of `Codec::decode` / `Codec::encode`).
    pub failed: bool,
}

impl<'a> WriteBuffer<'a> {
    pub fn new(buffer: &'a mut [u8]) -> Self {
        WriteBuffer {
            buffer,
            index: 0,
            failed: false,
        }
    }

    #[inline(always)]
    pub fn write_at(&mut self, index: usize, bytes: &[u8]) -> usize {
        let future_index = index + bytes.len();
        if future_index <= self.buffer.len() {
            self.buffer[index..future_index].copy_from_slice(bytes);
            future_index
        } else {
            self.failed = true;
            index
        }
    }

    #[inline(always)]
    pub fn ink(&mut self, signature: &mut WriteSignature) {
        self.write_at(signature.pos, &signature.value.to_le_bytes());
    }

    #[inline(always)]
    pub fn push(&mut self, bytes: &[u8]) {
        self.index = self.write_at(self.index, bytes);
    }

    #[inline(always)]
    pub fn skip(&mut self, length: usize) {
        self.index += length;
    }

    #[inline(always)]
    pub fn rewind(&mut self, length: usize) {
        self.index = self.index.saturating_sub(length);
    }
}
