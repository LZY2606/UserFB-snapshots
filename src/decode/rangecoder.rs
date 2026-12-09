use crate::decode::util;
use crate::error;
use crate::util::const_assert;
use byteorder::{BigEndian, ReadBytesExt};
use std::io;

pub struct RangeDecoder<'a, R>
where
    R: 'a + io::BufRead,
{
    pub stream: &'a mut R,
    pub range: u32,
    pub code: u32,
}

impl<'a, R> RangeDecoder<'a, R>
where
    R: io::BufRead,
{
    pub fn new(stream: &'a mut R) -> io::Result<Self> {
        let mut dec = Self {
            stream,
            range: 0xFFFF_FFFF,
            code: 0,
        };
        let _ = dec.stream.read_u8()?;
        dec.code = dec.stream.read_u32::<BigEndian>()?;
        lzma_debug!("0 {{ range: {:08x}, code: {:08x} }}", dec.range, dec.code);
        Ok(dec)
    }

    pub fn from_parts(stream: &'a mut R, range: u32, code: u32) -> Self {
        Self {
            stream,
            range,
            code,
        }
    }

    pub fn set(&mut self, range: u32, code: u32) {
        self.range = range;
        self.code = code;
    }

    pub fn read_into(&mut self, dst: &mut [u8]) -> io::Result<usize> {
        self.stream.read(dst)
    }

    #[inline]
    pub fn is_finished_ok(&mut self) -> io::Result<bool> {
        Ok(self.code == 0 && self.is_eof()?)
    }

    #[inline]
    pub fn is_eof(&mut self) -> io::Result<bool> {
        util::is_eof(self.stream)
    }

    #[inline]
    fn normalize(&mut self) -> io::Result<()> {
        lzma_trace!("  {{ range: {:08x}, code: {:08x} }}", self.range, self.code);
        if self.range < 0x0100_0000 {
            self.range <<= 8;
            self.code = (self.code << 8) ^ (self.stream.read_u8()? as u32);

            lzma_debug!("+ {{ range: {:08x}, code: {:08x} }}", self.range, self.code);
        }
        Ok(())
    }

    #[inline]
    fn get_bit(&mut self) -> error::Result<bool> {
        self.range >>= 1;

        let bit = self.code >= self.range;
        if bit {
            self.code -= self.range
        }

        self.normalize()?;
        Ok(bit)
    }

    pub fn get(&mut self, count: usize) -> error::Result<u32> {
        let mut result = 0u32;
        for _ in 0..count {
            result = (result << 1) ^ (self.get_bit()? as u32)
        }
        Ok(result)
    }

    #[inline]
    pub fn decode_bit(&mut self, prob: &mut u16, update: bool) -> io::Result<bool> {
        let bound: u32 = (self.range >> 11) * (*prob as u32);

        lzma_trace!(
            " bound: {:08x}, prob: {:04x}, bit: {}",
            bound,
            prob,
            (self.code > bound) as u8
        );
        if self.code < bound {
            if update {
                *prob += (0x800_u16 - *prob) >> 5;
            }
            self.range = bound;

            self.normalize()?;
            Ok(false)
        } else {
            if update {
                *prob -= *prob >> 5;
            }
            self.code -= bound;
            self.range -= bound;

            self.normalize()?;
            Ok(true)
        }
    }

    fn parse_bit_tree(
        &mut self,
        num_bits: usize,
        probs: &mut [u16],
        update: bool,
    ) -> io::Result<u32> {
        let mut tmp: u32 = 1;
        for _ in 0..num_bits {
            let bit = self.decode_bit(&mut probs[tmp as usize], update)?;
            tmp = (tmp << 1) ^ (bit as u32);
        }
        Ok(tmp - (1 << num_bits))
    }

    pub fn parse_reverse_bit_tree(
        &mut self,
        num_bits: usize,
        probs: &mut [u16],
        offset: usize,
        update: bool,
    ) -> io::Result<u32> {
        let mut result = 0u32;
        let mut tmp: usize = 1;
        for i in 0..num_bits {
            let bit = self.decode_bit(&mut probs[offset + tmp], update)?;
            tmp = (tmp << 1) ^ (bit as usize);
            result ^= (bit as u32) << i;
        }
        Ok(result)
    }
}

#[derive(Debug, Clone)]
pub struct BitTree<const PROBS_ARRAY_LEN: usize> {
    probs: [u16; PROBS_ARRAY_LEN],
}

impl<const PROBS_ARRAY_LEN: usize> BitTree<PROBS_ARRAY_LEN> {
    pub fn new() -> Self {
        // The validity of PROBS_ARRAY_LEN is checked at compile-time with a macro
        // that confirms that the argument P passed is indeed 1 << N for
        // some N using usize::trailing_zeros to calculate floor(log_2(P)).
        //
        // Thus, BitTree<const P: usize> is only valid for any P such that
        // P = 2 ** floor(log_2(P)), where P is the length of the probability array
        // of the BitTree. This maintains the invariant that P = 1 << N.
        //
        // This precondition must be checked for any way to construct a new, valid
        // instance of BitTree. Here it is checked for BitTree::new(), but if
        // another function is added that returns a new instance of BitTree,
        // this assertion must be checked there as well.
        const_assert!("BitTree's PROBS_ARRAY_LEN parameter must be a power of 2",
            PROBS_ARRAY_LEN: usize => (1 << (PROBS_ARRAY_LEN.trailing_zeros() as usize)) == PROBS_ARRAY_LEN);
        BitTree {
            probs: [0x400; PROBS_ARRAY_LEN],
        }
    }

    // NUM_BITS is derived from PROBS_ARRAY_LEN because of the lack of
    // generic const expressions. Where PROBS_ARRAY_LEN is a power of 2,
    // NUM_BITS can be derived by the number of trailing zeroes.
    const NUM_BITS: usize = PROBS_ARRAY_LEN.trailing_zeros() as usize;

    pub fn parse<R: io::BufRead>(
        &mut self,
        rangecoder: &mut RangeDecoder<R>,
        update: bool,
    ) -> io::Result<u32> {
        rangecoder.parse_bit_tree(Self::NUM_BITS, &mut self.probs, update)
    }

    pub fn parse_reverse<R: io::BufRead>(
        &mut self,
        rangecoder: &mut RangeDecoder<R>,
        update: bool,
    ) -> io::Result<u32> {
        rangecoder.parse_reverse_bit_tree(Self::NUM_BITS, &mut self.probs, 0, update)
    }
}

#[derive(Debug)]
pub struct LenDecoder {
    choice: u16,
    choice2: u16,
    low_coder: [BitTree<{ 1 << 3 }>; 16],
    mid_coder: [BitTree<{ 1 << 3 }>; 16],
    high_coder: BitTree<{ 1 << 8 }>,
}
impl LenDecoder {
    pub fn new() -> Self {
        LenDecoder {
            choice: 0x400,
            choice2: 0x400,
            low_coder: [
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
            ],
            mid_coder: [
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
                BitTree::new(),
            ],
            high_coder: BitTree::new(),
        }
    }

    pub fn decode<R: io::BufRead>(
        &mut self,
        rangecoder: &mut RangeDecoder<R>,
        pos_state: usize,
        update: bool,
    ) -> io::Result<usize> {
        if !rangecoder.decode_bit(&mut self.choice, update)? {
            Ok(self.low_coder[pos_state].parse(rangecoder, update)? as usize)
        } else if !rangecoder.decode_bit(&mut self.choice2, update)? {
            Ok(self.mid_coder[pos_state].parse(rangecoder, update)? as usize + 8)
        } else {
            Ok(self.high_coder.parse(rangecoder, update)? as usize + 16)
        }
    }

    /// Decode a length using a slice-backed range decoder (LZMA2 fast path).
    #[inline(always)]
    pub fn decode_slice(
        &mut self,
        rangecoder: &mut SliceRangeDecoder<'_>,
        pos_state: usize,
    ) -> error::Result<usize> {
        if !rangecoder.decode_bit(&mut self.choice)? {
            Ok(self.low_coder[pos_state].parse_slice(rangecoder)? as usize)
        } else if !rangecoder.decode_bit(&mut self.choice2)? {
            Ok(self.mid_coder[pos_state].parse_slice(rangecoder)? as usize + 8)
        } else {
            Ok(self.high_coder.parse_slice(rangecoder)? as usize + 16)
        }
    }
}

/// A range decoder reading directly from a contiguous LZMA2 chunk payload.
///
/// This implements the same arithmetic as [`RangeDecoder`] but reads
/// normalization bytes by indexed access into the chunk slice instead of
/// going through a generic [`io::Read`] chain. The chunk is exactly the
/// declared packed size, so running past its end is a corrupt stream and is
/// reported as an error rather than panicking.
pub struct SliceRangeDecoder<'a> {
    data: &'a [u8],
    pos: usize,
    pub range: u32,
    pub code: u32,
}

impl<'a> SliceRangeDecoder<'a> {
    /// Initialize from the 5-byte range-coder header at the start of a
    /// chunk payload. The first byte is the mandatory zero initialization
    /// byte (validated, as liblzma does).
    pub fn new(data: &'a [u8]) -> error::Result<Self> {
        if data.len() < 5 {
            return Err(error::Error::LzmaError(
                "LZMA2 chunk payload is shorter than the 5-byte range coder header".to_string(),
            ));
        }
        if data[0] != 0 {
            return Err(error::Error::LzmaError(
                "LZMA2 range coder initial byte must be 0x00".to_string(),
            ));
        }
        let code = u32::from_be_bytes([data[1], data[2], data[3], data[4]]);
        Ok(Self {
            data,
            pos: 5,
            range: 0xFFFF_FFFF,
            code,
        })
    }

    /// Number of payload bytes consumed so far (including the 5 init bytes).
    #[inline]
    pub fn consumed(&self) -> usize {
        self.pos
    }

    #[inline(always)]
    fn normalize(&mut self) -> error::Result<()> {
        if self.range < 0x0100_0000 {
            self.range <<= 8;
            if self.pos >= self.data.len() {
                return Err(error::Error::LzmaError(
                    "LZMA range decoder read past the end of the chunk".to_string(),
                ));
            }
            let byte = self.data[self.pos];
            self.pos += 1;
            self.code = (self.code << 8) | byte as u32;
        }
        Ok(())
    }

    pub fn get(&mut self, count: usize) -> error::Result<u32> {
        let mut result = 0u32;
        for _ in 0..count {
            self.range >>= 1;
            let bit = self.code >= self.range;
            if bit {
                self.code -= self.range;
            }
            self.normalize()?;
            result = (result << 1) ^ (bit as u32);
        }
        Ok(result)
    }

    /// Decode one binary probability decision. This is the hottest operation
    /// in the decoder; always inline it so the whole symbol loop stays in
    /// one codegen unit and the slice bounds check can be optimized.
    #[inline(always)]
    pub fn decode_bit(&mut self, prob: &mut u16) -> error::Result<bool> {
        let bound: u32 = (self.range >> 11) * (*prob as u32);

        if self.code < bound {
            *prob += (0x800_u16 - *prob) >> 5;
            self.range = bound;
            self.normalize()?;
            Ok(false)
        } else {
            *prob -= *prob >> 5;
            self.code -= bound;
            self.range -= bound;
            self.normalize()?;
            Ok(true)
        }
    }

    /// Decode a variable-width forward bit tree.
    #[inline(always)]
    pub fn parse_bit_tree(
        &mut self,
        num_bits: usize,
        probs: &mut [u16],
    ) -> error::Result<u32> {
        let mut tmp: u32 = 1;
        for _ in 0..num_bits {
            let bit = self.decode_bit(&mut probs[tmp as usize])?;
            tmp = (tmp << 1) ^ (bit as u32);
        }
        Ok(tmp - (1 << num_bits))
    }

    /// Decode a reverse bit tree (bits are emitted from low to high).
    #[inline(always)]
    pub fn parse_reverse_bit_tree(
        &mut self,
        num_bits: usize,
        probs: &mut [u16],
        offset: usize,
    ) -> error::Result<u32> {
        let mut result = 0u32;
        let mut tmp: usize = 1;
        for i in 0..num_bits {
            let bit = self.decode_bit(&mut probs[offset + tmp])?;
            tmp = (tmp << 1) ^ (bit as usize);
            result ^= (bit as u32) << i;
        }
        Ok(result)
    }
}

impl<const PROBS_ARRAY_LEN: usize> BitTree<PROBS_ARRAY_LEN> {
    /// Decode this tree with a slice-backed range decoder.
    #[inline(always)]
    pub fn parse_slice(
        &mut self,
        rangecoder: &mut SliceRangeDecoder<'_>,
    ) -> error::Result<u32> {
        // NUM_BITS is a compile-time constant for this BitTree; the
        // #[inline(always)] chain lets the loop be unrolled.
        rangecoder.parse_bit_tree(Self::NUM_BITS, &mut self.probs)
    }

    /// Decode this reverse tree with a slice-backed range decoder.
    #[inline(always)]
    pub fn parse_reverse_slice(
        &mut self,
        rangecoder: &mut SliceRangeDecoder<'_>,
    ) -> error::Result<u32> {
        rangecoder.parse_reverse_bit_tree(Self::NUM_BITS, &mut self.probs, 0)
    }
}
