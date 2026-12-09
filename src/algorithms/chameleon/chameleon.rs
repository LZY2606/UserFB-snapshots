use crate::algorithms::PLAIN_FLAG;
use crate::codec::codec::Codec;
use crate::codec::decoder::Decoder;
use crate::codec::quad_encoder::QuadEncoder;
use crate::errors::decode_error::DecodeError;
use crate::errors::encode_error::EncodeError;
use crate::io::read_buffer::ReadBuffer;
use crate::io::read_signature::ReadSignature;
use crate::io::write_buffer::WriteBuffer;
use crate::io::write_signature::WriteSignature;
use crate::{BIT_SIZE_U16, BIT_SIZE_U32, BYTE_SIZE_U32};
use std::cell::RefCell;
use std::slice::{from_raw_parts, from_raw_parts_mut};

pub(crate) const CHAMELEON_HASH_BITS: usize = BIT_SIZE_U16;
pub(crate) const CHAMELEON_HASH_MULTIPLIER: u32 = 0x9D6EF916;

pub(crate) const FLAG_SIZE_BITS: u8 = 1;
pub(crate) const MAP_FLAG: u64 = 0x1;

pub(crate) const PLAIN_PLAIN_FLAGS: u64 = (PLAIN_FLAG << 1) | PLAIN_FLAG;
pub(crate) const MAP_PLAIN_FLAGS: u64 = (PLAIN_FLAG << 1) | MAP_FLAG;
pub(crate) const PLAIN_MAP_FLAGS: u64 = (MAP_FLAG << 1) | PLAIN_FLAG;
// pub(crate) const _MAP_MAP_FLAGS: u64 = (MAP_FLAG << 1) | MAP_FLAG;

pub(crate) const DECODE_TWIN_FLAG_MASK: u64 = 0x3;
pub(crate) const DECODE_TWIN_FLAG_MASK_BITS: u8 = 2;
pub(crate) const DECODE_FLAG_MASK: u64 = 0x1;
pub(crate) const DECODE_FLAG_MASK_BITS: u8 = 1;

/// Reset semantics without zeroing the map: every map slot has a generation
/// byte stamped with the coding session that last wrote it. Slots stamped
/// with an older generation read as zero, exactly as if the map had been
/// zeroed, which makes resetting the codec state an O(1) generation bump.
/// The value map stays 4 bytes per slot like a plain dictionary; the small
/// sidecar of generation bytes is cache-friendly.
pub struct State {
    pub(crate) chunk_map: Box<[u32; 1 << CHAMELEON_HASH_BITS]>,
    pub(crate) generations: Box<[u8; 1 << CHAMELEON_HASH_BITS]>,
    pub(crate) generation: u8,
}

impl State {
    #[inline(always)]
    pub(crate) fn read_chunk(&self, hash: usize) -> u32 {
        if self.generations[hash] == self.generation { self.chunk_map[hash] } else { 0 }
    }

    #[inline(always)]
    pub(crate) fn write_chunk(&mut self, hash: usize, chunk: u32) {
        self.chunk_map[hash] = chunk;
        self.generations[hash] = self.generation;
    }

    #[inline(always)]
    pub(crate) fn bump_generation(&mut self) {
        self.generation = self.generation.wrapping_add(1);
        if self.generation == 0 {
            // Wrapped around (once every 255 resets): re-stamp everything as stale.
            self.generations.fill(0);
            self.generation = 1;
        }
    }
}

pub struct Chameleon {
    pub state: State,
}

thread_local! {
    /// Reused by the one-shot `decode` entry point, reset before every call so
    /// each decode behaves exactly as if it ran on a fresh instance.
    static ONE_SHOT_DECODER: RefCell<Chameleon> = RefCell::new(Chameleon::new());
}

impl Chameleon {
    pub fn new() -> Self {
        Chameleon {
            state: State {
                chunk_map: vec![0u32; 1 << CHAMELEON_HASH_BITS].into_boxed_slice().try_into().unwrap(),
                generations: vec![0u8; 1 << CHAMELEON_HASH_BITS].into_boxed_slice().try_into().unwrap(),
                generation: 1,
            },
        }
    }

    pub fn encode(input: &[u8], output: &mut [u8]) -> Result<usize, EncodeError> {
        let mut chameleon = Chameleon::new();
        chameleon.encode(input, output)
    }

    pub fn decode(input: &[u8], output: &mut [u8]) -> Result<usize, DecodeError> {
        ONE_SHOT_DECODER.with(|decoder| {
            let mut chameleon = decoder.borrow_mut();
            chameleon.clear_state();
            chameleon.decode(input, output)
        })
    }

    #[unsafe(no_mangle)]
    pub extern "C" fn chameleon_encode(input: *const u8, input_size: usize, output: *mut u8, output_size: usize) -> usize {
        unsafe { Self::encode(from_raw_parts(input, input_size), from_raw_parts_mut(output, output_size)).unwrap_or(0) }
    }

    #[unsafe(no_mangle)]
    pub extern "C" fn chameleon_decode(input: *const u8, input_size: usize, output: *mut u8, output_size: usize) -> usize {
        unsafe { Self::decode(from_raw_parts(input, input_size), from_raw_parts_mut(output, output_size)).unwrap_or(0) }
    }

    #[unsafe(no_mangle)]
    pub extern "C" fn chameleon_safe_encode_buffer_size(size: usize) -> usize {
        Self::safe_encode_buffer_size(size)
    }
}

impl QuadEncoder for Chameleon {
    #[inline(always)]
    fn encode_quad(&mut self, quad: u32, out_buffer: &mut WriteBuffer, signature: &mut WriteSignature) {
        let hash_u16 = (quad.wrapping_mul(CHAMELEON_HASH_MULTIPLIER) >> (BIT_SIZE_U32 - CHAMELEON_HASH_BITS)) as u16;
        let dictionary_value = self.state.read_chunk(hash_u16 as usize);
        if dictionary_value != quad {
            signature.push_bits(PLAIN_FLAG, FLAG_SIZE_BITS);
            out_buffer.push(&quad.to_le_bytes());

            self.state.write_chunk(hash_u16 as usize, quad);
        } else {
            signature.push_bits(MAP_FLAG, FLAG_SIZE_BITS);
            out_buffer.push(&hash_u16.to_le_bytes());
        }
    }
}

impl Decoder for Chameleon {
    #[inline(always)]
    fn decode_unit(&mut self, in_buffer: &mut ReadBuffer, signature: &mut ReadSignature, out_buffer: &mut WriteBuffer) {
        // Safety: `decode_unit` is only called with a full unit of input
        // remaining (8 bytes for chameleon, its worst-case consumption).
        let (quad_a, quad_b) = match signature.read_bits(DECODE_TWIN_FLAG_MASK, DECODE_TWIN_FLAG_MASK_BITS) {
            PLAIN_PLAIN_FLAGS => { (self.plain_quad(unsafe { in_buffer.read_u32_le_unchecked() }), self.plain_quad(unsafe { in_buffer.read_u32_le_unchecked() })) }
            MAP_PLAIN_FLAGS => { (self.map_quad(unsafe { in_buffer.read_u16_le_unchecked() }), self.plain_quad(unsafe { in_buffer.read_u32_le_unchecked() })) }
            PLAIN_MAP_FLAGS => { (self.plain_quad(unsafe { in_buffer.read_u32_le_unchecked() }), self.map_quad(unsafe { in_buffer.read_u16_le_unchecked() })) }
            _ => { (self.map_quad(unsafe { in_buffer.read_u16_le_unchecked() }), self.map_quad(unsafe { in_buffer.read_u16_le_unchecked() })) }
        };
        out_buffer.push(&((quad_b as u64) << 32 | quad_a as u64).to_le_bytes());
    }

    #[inline(always)]
    fn decode_partial_unit(&mut self, in_buffer: &mut ReadBuffer, signature: &mut ReadSignature, out_buffer: &mut WriteBuffer) -> bool {
        for _ in 0..Self::decode_unit_size() / BYTE_SIZE_U32 {
            let quad = match signature.read_bits(DECODE_FLAG_MASK, DECODE_FLAG_MASK_BITS) {
                PLAIN_FLAG => {
                    match in_buffer.remaining() {
                        0 => { return true; }
                        1..=3 => {
                            out_buffer.push(in_buffer.read(in_buffer.remaining()));
                            return true;
                        }
                        _ => { self.decode_plain(in_buffer) }
                    }
                }
                _ => { self.decode_map(in_buffer) }
            };
            out_buffer.push(&quad.to_le_bytes());
        }
        false
    }
}

impl Chameleon {
    #[inline(always)]
    fn decode_plain(&mut self, in_buffer: &mut ReadBuffer) -> u32 {
        let quad = in_buffer.read_u32_le();
        self.plain_quad(quad)
    }

    #[inline(always)]
    fn decode_map(&mut self, in_buffer: &mut ReadBuffer) -> u32 {
        let hash = in_buffer.read_u16_le();
        self.map_quad(hash)
    }

    #[inline(always)]
    fn plain_quad(&mut self, quad: u32) -> u32 {
        let hash = (quad.wrapping_mul(CHAMELEON_HASH_MULTIPLIER) >> (BIT_SIZE_U32 - CHAMELEON_HASH_BITS)) as u16;
        self.state.write_chunk(hash as usize, quad);
        quad
    }

    #[inline(always)]
    fn map_quad(&mut self, hash: u16) -> u32 {
        self.state.read_chunk(hash as usize)
    }
}

impl Codec for Chameleon {
    #[inline(always)]
    fn block_size() -> usize { BYTE_SIZE_U32 * (Self::signature_significant_bytes() << 3) }

    #[inline(always)]
    fn decode_unit_size() -> usize { 8 }

    #[inline(always)]
    fn signature_significant_bytes() -> usize { 8 }

    fn clear_state(&mut self) {
        self.state.bump_generation();
    }
}
