pub struct ReadBuffer<'a> {
    pub buffer: &'a [u8],
    pub index: usize,
    /// Set when a read went out of bounds. Sticky: once set, the buffer is
    /// considered poisoned and the decoding process must be aborted by the
    /// caller (checked at the end of `Codec::decode` / `Codec::encode`).
    pub failed: bool,
}

impl<'a> ReadBuffer<'a> {
    pub fn new(buffer: &'a [u8]) -> Self {
        ReadBuffer {
            buffer,
            index: 0,
            failed: false,
        }
    }

    #[inline(always)]
    pub fn remaining(&self) -> usize {
        self.buffer.len() - self.index
    }

    #[inline(always)]
    pub fn read(&mut self, n: usize) -> &[u8] {
        if self.remaining() >= n {
            let end_index = self.index + n;
            let array = &self.buffer[self.index..end_index];
            self.index = end_index;
            array
        } else {
            self.failed = true;
            self.index = self.buffer.len();
            &[]
        }
    }

    #[inline(always)]
    pub fn rewind(&mut self, n: usize) {
        self.index = self.index.saturating_sub(n);
    }

    #[inline(always)]
    pub fn read_u64_le(&mut self) -> u64 {
        if self.remaining() >= size_of::<u64>() {
            let value = u64::from_le_bytes(self.buffer[self.index..self.index + size_of::<u64>()].try_into().unwrap());
            self.index += size_of::<u64>();
            value
        } else {
            self.failed = true;
            self.index = self.buffer.len();
            0
        }
    }

    #[inline(always)]
    pub fn read_u32_le(&mut self) -> u32 {
        if self.remaining() >= size_of::<u32>() {
            let value = u32::from_le_bytes(self.buffer[self.index..self.index + size_of::<u32>()].try_into().unwrap());
            self.index += size_of::<u32>();
            value
        } else {
            self.failed = true;
            self.index = self.buffer.len();
            0
        }
    }

    /// Reads a u32 without bounds checking.
    ///
    /// # Safety
    ///
    /// The caller must guarantee at least 4 readable bytes remain. Block
    /// decoding upholds this structurally: the main loop only starts a block
    /// when the whole block's worst-case consumption is present, and the tail
    /// loop only decodes a full unit while a full unit's worth of input
    /// remains.
    #[inline(always)]
    pub unsafe fn read_u32_le_unchecked(&mut self) -> u32 {
        debug_assert!(self.remaining() >= size_of::<u32>());
        let value = u32::from_le_bytes(unsafe { self.buffer.get_unchecked(self.index..self.index + size_of::<u32>()) }.try_into().unwrap());
        self.index += size_of::<u32>();
        value
    }

    #[inline(always)]
    pub fn read_u16_le(&mut self) -> u16 {
        if self.remaining() >= size_of::<u16>() {
            let value = u16::from_le_bytes(self.buffer[self.index..self.index + size_of::<u16>()].try_into().unwrap());
            self.index += size_of::<u16>();
            value
        } else {
            self.failed = true;
            self.index = self.buffer.len();
            0
        }
    }

    /// Reads a u16 without bounds checking.
    ///
    /// # Safety
    ///
    /// The caller must guarantee at least 2 readable bytes remain. Block
    /// decoding upholds this structurally: the main loop only starts a block
    /// when the whole block's worst-case consumption is present, and the tail
    /// loop only decodes a full unit while a full unit's worth of input
    /// remains.
    #[inline(always)]
    pub unsafe fn read_u16_le_unchecked(&mut self) -> u16 {
        debug_assert!(self.remaining() >= size_of::<u16>());
        let value = u16::from_le_bytes(unsafe { self.buffer.get_unchecked(self.index..self.index + size_of::<u16>()) }.try_into().unwrap());
        self.index += size_of::<u16>();
        value
    }
}
