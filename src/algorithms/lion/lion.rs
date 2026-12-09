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
use crate::{BIT_SIZE_U16, BIT_SIZE_U32, BYTE_SIZE_U16, BYTE_SIZE_U32};
use std::cell::RefCell;
use std::slice::{from_raw_parts, from_raw_parts_mut};

pub(crate) const LION_HASH_BITS: usize = BIT_SIZE_U16;
pub(crate) const LION_HASH_MULTIPLIER: u32 = 0x9D6EF916;


pub(crate) const FLAG_SIZE_BITS: u8 = 3;
pub(crate) const PREDICTED_A_FLAG: u64 = 0x1;
pub(crate) const PREDICTED_B_FLAG: u64 = 0x2;
pub(crate) const PREDICTED_C_FLAG: u64 = 0x3;
pub(crate) const PREDICTED_D_FLAG: u64 = 0x4;
pub(crate) const PREDICTED_E_FLAG: u64 = 0x5;
pub(crate) const MAP_A_FLAG: u64 = 0x6;
pub(crate) const MAP_B_FLAG: u64 = 0x7;
pub(crate) const DECODE_FLAG_MASK: u64 = 0x7;
pub(crate) const DECODE_FLAG_MASK_BITS: u8 = 3;

pub struct State {
    pub(crate) last_hash: u16,
    pub(crate) chunk_map: Box<[ChunkData; 1 << LION_HASH_BITS]>,
    pub(crate) prediction_map: Box<[PredictionData; 1 << LION_HASH_BITS]>,
    pub(crate) generation: u32,
}

/// Map entries are stamped with the generation of the coding session that
/// last wrote them. Entries stamped with an older generation read as zero,
/// exactly as if the maps had been zeroed, which makes resetting the codec
/// state an O(1) generation bump instead of zeroing the whole maps.
#[derive(Copy, Clone, Debug)]
pub struct ChunkData {
    pub(crate) generation: u32,
    pub(crate) chunk_a: u32,
    pub(crate) chunk_b: u32,
}

#[derive(Copy, Clone, Debug)]
pub struct PredictionData {
    pub(crate) generation: u32,
    pub(crate) next_a: u32,
    pub(crate) next_b: u32,
    pub(crate) next_c: u32,
    pub(crate) next_d: u32,
    pub(crate) next_e: u32,
}

impl State {
    #[inline(always)]
    pub(crate) fn read_chunk(&self, hash: usize) -> (u32, u32) {
        let entry = self.chunk_map[hash];
        if entry.generation == self.generation { (entry.chunk_a, entry.chunk_b) } else { (0, 0) }
    }

    #[inline(always)]
    pub(crate) fn read_predictions(&self, hash: usize) -> (u32, u32, u32, u32, u32) {
        let entry = self.prediction_map[hash];
        if entry.generation == self.generation {
            (entry.next_a, entry.next_b, entry.next_c, entry.next_d, entry.next_e)
        } else {
            (0, 0, 0, 0, 0)
        }
    }

    #[inline(always)]
    pub(crate) fn write_chunk(&mut self, hash: usize, chunk_a: u32, chunk_b: u32) {
        self.chunk_map[hash] = ChunkData { generation: self.generation, chunk_a, chunk_b };
    }

    #[inline(always)]
    pub(crate) fn write_predictions(&mut self, hash: usize, next_a: u32, next_b: u32, next_c: u32, next_d: u32, next_e: u32) {
        self.prediction_map[hash] = PredictionData { generation: self.generation, next_a, next_b, next_c, next_d, next_e };
    }

    #[inline(always)]
    pub(crate) fn shift_predictions(&mut self, hash: usize, quad: u32) {
        let (next_a, next_b, next_c, next_d, _) = self.read_predictions(hash);
        self.write_predictions(hash, quad, next_a, next_b, next_c, next_d);
    }

    #[inline(always)]
    pub(crate) fn bump_generation(&mut self) {
        self.last_hash = 0;
        self.generation = self.generation.wrapping_add(1);
        if self.generation == 0 {
            // Wrapped around (once every 2^32 resets): re-stamp everything as stale.
            self.chunk_map.fill(ChunkData { generation: u32::MAX, chunk_a: 0, chunk_b: 0 });
            self.prediction_map.fill(PredictionData { generation: u32::MAX, next_a: 0, next_b: 0, next_c: 0, next_d: 0, next_e: 0 });
            self.generation = 1;
        }
    }
}

pub struct Lion {
    pub state: State,
}

thread_local! {
    /// Reused by the one-shot `decode` entry point, reset before every call so
    /// each decode behaves exactly as if it ran on a fresh instance.
    static ONE_SHOT_DECODER: RefCell<Lion> = RefCell::new(Lion::new());
}

impl Lion {
    pub fn new() -> Self {
        Lion {
            state: State {
                last_hash: 0,
                chunk_map: vec![ChunkData { generation: 0, chunk_a: 0, chunk_b: 0 }; 1 << LION_HASH_BITS].into_boxed_slice().try_into().unwrap(),
                prediction_map: vec![PredictionData { generation: 0, next_a: 0, next_b: 0, next_c: 0, next_d: 0, next_e: 0 }; 1 << LION_HASH_BITS].into_boxed_slice().try_into().unwrap(),
                generation: 1,
            },
        }
    }

    pub fn encode(input: &[u8], output: &mut [u8]) -> Result<usize, EncodeError> {
        let mut lion = Lion::new();
        lion.encode(input, output)
    }

    pub fn decode(input: &[u8], output: &mut [u8]) -> Result<usize, DecodeError> {
        ONE_SHOT_DECODER.with(|decoder| {
            let mut lion = decoder.borrow_mut();
            lion.clear_state();
            lion.decode(input, output)
        })
    }

    #[inline(always)]
    fn decode_plain(&mut self, in_buffer: &mut ReadBuffer) -> (u16, u32) {
        let quad = in_buffer.read_u32_le();
        self.plain_quad(quad)
    }

    #[inline(always)]
    fn plain_quad(&mut self, quad: u32) -> (u16, u32) {
        let hash = (quad.wrapping_mul(LION_HASH_MULTIPLIER) >> (BIT_SIZE_U32 - LION_HASH_BITS)) as u16;

        let (chunk_a, _) = self.state.read_chunk(hash as usize);
        self.state.write_chunk(hash as usize, quad, chunk_a);

        self.state.shift_predictions(self.state.last_hash as usize, quad);

        (hash, quad)
    }

    #[inline(always)]
    fn decode_map_a(&mut self, in_buffer: &mut ReadBuffer) -> (u16, u32) {
        let hash = in_buffer.read_u16_le();
        self.map_a_quad(hash)
    }

    #[inline(always)]
    fn map_a_quad(&mut self, hash: u16) -> (u16, u32) {
        let (quad, _) = self.state.read_chunk(hash as usize);

        self.state.shift_predictions(self.state.last_hash as usize, quad);

        (hash, quad)
    }

    #[inline(always)]
    fn decode_map_b(&mut self, in_buffer: &mut ReadBuffer) -> (u16, u32) {
        let hash = in_buffer.read_u16_le();
        self.map_b_quad(hash)
    }

    #[inline(always)]
    fn map_b_quad(&mut self, hash: u16) -> (u16, u32) {
        let (chunk_a, chunk_b) = self.state.read_chunk(hash as usize);
        let quad = chunk_b;
        self.state.write_chunk(hash as usize, quad, chunk_a);

        self.state.shift_predictions(self.state.last_hash as usize, quad);

        (hash, quad)
    }

    #[inline(always)]
    fn decode_predicted_a(&mut self) -> (u16, u32) {
        let (quad, _, _, _, _) = self.state.read_predictions(self.state.last_hash as usize);
        let hash = (quad.wrapping_mul(LION_HASH_MULTIPLIER) >> (BIT_SIZE_U32 - LION_HASH_BITS)) as u16;

        (hash, quad)
    }

    #[inline(always)]
    fn decode_predicted_b(&mut self) -> (u16, u32) {
        let (next_a, next_b, next_c, next_d, next_e) = self.state.read_predictions(self.state.last_hash as usize);
        let quad = next_b;
        let hash = (quad.wrapping_mul(LION_HASH_MULTIPLIER) >> (BIT_SIZE_U32 - LION_HASH_BITS)) as u16;

        self.state.write_predictions(self.state.last_hash as usize, quad, next_a, next_c, next_d, next_e);

        (hash, quad)
    }

    #[inline(always)]
    fn decode_predicted_c(&mut self) -> (u16, u32) {
        let (next_a, next_b, next_c, next_d, next_e) = self.state.read_predictions(self.state.last_hash as usize);
        let quad = next_c;
        let hash = (quad.wrapping_mul(LION_HASH_MULTIPLIER) >> (BIT_SIZE_U32 - LION_HASH_BITS)) as u16;

        self.state.write_predictions(self.state.last_hash as usize, quad, next_a, next_b, next_d, next_e);

        (hash, quad)
    }

    #[inline(always)]
    fn decode_predicted_d(&mut self) -> (u16, u32) {
        let (next_a, next_b, next_c, next_d, next_e) = self.state.read_predictions(self.state.last_hash as usize);
        let quad = next_d;
        let hash = (quad.wrapping_mul(LION_HASH_MULTIPLIER) >> (BIT_SIZE_U32 - LION_HASH_BITS)) as u16;

        self.state.write_predictions(self.state.last_hash as usize, quad, next_a, next_b, next_c, next_e);

        (hash, quad)
    }

    #[inline(always)]
    fn decode_predicted_e(&mut self) -> (u16, u32) {
        let (next_a, next_b, next_c, next_d, next_e) = self.state.read_predictions(self.state.last_hash as usize);
        let quad = next_e;
        let hash = (quad.wrapping_mul(LION_HASH_MULTIPLIER) >> (BIT_SIZE_U32 - LION_HASH_BITS)) as u16;

        self.state.write_predictions(self.state.last_hash as usize, quad, next_a, next_b, next_c, next_d);

        (hash, quad)
    }

    #[inline(always)]
    fn update_last_hash(&mut self, hash_u16: u16) {
        self.state.last_hash = hash_u16;
    }

    #[unsafe(no_mangle)]
    pub extern "C" fn lion_encode(input: *const u8, input_size: usize, output: *mut u8, output_size: usize) -> usize {
        unsafe { Self::encode(from_raw_parts(input, input_size), from_raw_parts_mut(output, output_size)).unwrap_or(0) }
    }

    #[unsafe(no_mangle)]
    pub extern "C" fn lion_decode(input: *const u8, input_size: usize, output: *mut u8, output_size: usize) -> usize {
        unsafe { Self::decode(from_raw_parts(input, input_size), from_raw_parts_mut(output, output_size)).unwrap_or(0) }
    }

    #[unsafe(no_mangle)]
    pub extern "C" fn lion_safe_encode_buffer_size(size: usize) -> usize {
        Self::safe_encode_buffer_size(size)
    }
}

impl QuadEncoder for Lion {
    #[inline(always)]
    fn encode_quad(&mut self, quad: u32, out_buffer: &mut WriteBuffer, signature: &mut WriteSignature) {
        let hash_u16 = (quad.wrapping_mul(LION_HASH_MULTIPLIER) >> (BIT_SIZE_U32 - LION_HASH_BITS)) as u16;
        let last_hash = self.state.last_hash as usize;
        let (next_a, next_b, next_c, next_d, next_e) = self.state.read_predictions(last_hash);
        let (offer_a, offer_b) = self.state.read_chunk(hash_u16 as usize);

        if next_a != quad {
            if next_b != quad {
                if next_c != quad {
                    if next_d != quad {
                        if next_e != quad {
                            if offer_a != quad {
                                if offer_b != quad {
                                    signature.push_bits(PLAIN_FLAG, FLAG_SIZE_BITS); // Plain
                                    out_buffer.push(&quad.to_le_bytes());
                                } else {
                                    signature.push_bits(MAP_B_FLAG, FLAG_SIZE_BITS); // Map B
                                    out_buffer.push(&hash_u16.to_le_bytes());
                                }
                                self.state.write_chunk(hash_u16 as usize, quad, offer_a);

                                self.state.shift_predictions(last_hash, quad);
                            } else {
                                signature.push_bits(MAP_A_FLAG, FLAG_SIZE_BITS); // Map A
                                out_buffer.push(&hash_u16.to_le_bytes());

                                self.state.shift_predictions(last_hash, quad);
                            }
                        } else {
                            signature.push_bits(PREDICTED_E_FLAG, FLAG_SIZE_BITS); // Predicted E

                            self.state.shift_predictions(last_hash, quad);
                        }
                    } else {
                        signature.push_bits(PREDICTED_D_FLAG, FLAG_SIZE_BITS); // Predicted D

                        self.state.write_predictions(last_hash, quad, next_a, next_b, next_c, next_e);
                    }
                } else {
                    signature.push_bits(PREDICTED_C_FLAG, FLAG_SIZE_BITS); // Predicted C

                    self.state.write_predictions(last_hash, quad, next_a, next_b, next_d, next_e);
                }
            } else {
                signature.push_bits(PREDICTED_B_FLAG, FLAG_SIZE_BITS); // Predicted B

                self.state.write_predictions(last_hash, quad, next_a, next_c, next_d, next_e);
            }
        } else {
            signature.push_bits(PREDICTED_A_FLAG, FLAG_SIZE_BITS); // Predicted A
        }

        self.update_last_hash(hash_u16);
    }
}

impl Decoder for Lion {
    #[inline(always)]
    fn decode_unit(&mut self, in_buffer: &mut ReadBuffer, signature: &mut ReadSignature, out_buffer: &mut WriteBuffer) {
        // Safety: `decode_unit` is only called with a full unit of input
        // remaining (4 bytes for lion, its worst-case consumption).
        let (hash, quad) = match signature.read_bits(DECODE_FLAG_MASK, DECODE_FLAG_MASK_BITS) {
            PREDICTED_B_FLAG => { self.decode_predicted_b() }
            PREDICTED_C_FLAG => { self.decode_predicted_c() }
            PREDICTED_D_FLAG => { self.decode_predicted_d() }
            PREDICTED_E_FLAG => { self.decode_predicted_e() }
            MAP_A_FLAG => { self.map_a_quad(unsafe { in_buffer.read_u16_le_unchecked() }) }
            MAP_B_FLAG => { self.map_b_quad(unsafe { in_buffer.read_u16_le_unchecked() }) }
            PLAIN_FLAG => { self.plain_quad(unsafe { in_buffer.read_u32_le_unchecked() }) }
            _ => { self.decode_predicted_a() }
        };
        self.state.last_hash = hash;
        out_buffer.push(&quad.to_le_bytes());
    }

    #[inline(always)]
    fn decode_partial_unit(&mut self, in_buffer: &mut ReadBuffer, signature: &mut ReadSignature, out_buffer: &mut WriteBuffer) -> bool {
        let (hash, quad) = match signature.read_bits(DECODE_FLAG_MASK, DECODE_FLAG_MASK_BITS) {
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
            PREDICTED_B_FLAG => { self.decode_predicted_b() }
            PREDICTED_C_FLAG => { self.decode_predicted_c() }
            PREDICTED_D_FLAG => { self.decode_predicted_d() }
            PREDICTED_E_FLAG => { self.decode_predicted_e() }
            MAP_A_FLAG => { self.decode_map_a(in_buffer) }
            MAP_B_FLAG => { self.decode_map_b(in_buffer) }
            _ => { self.decode_predicted_a() }
        };
        self.state.last_hash = hash;
        out_buffer.push(&quad.to_le_bytes());
        false
    }
}

impl Codec for Lion {
    #[inline(always)]
    fn block_size() -> usize { BYTE_SIZE_U32 * (Self::signature_significant_bytes() << 3) / FLAG_SIZE_BITS as usize }

    #[inline(always)]
    fn decode_unit_size() -> usize { 4 }

    #[inline(always)]
    fn signature_significant_bytes() -> usize { 6 }

    fn clear_state(&mut self) {
        self.state.bump_generation();
    }

    #[inline(always)]
    fn write_signature(out_buffer: &mut WriteBuffer, signature: &mut WriteSignature) {
        out_buffer.write_at(signature.pos, &signature.value.to_le_bytes()[0..Self::signature_significant_bytes()]);
    }

    #[inline(always)]
    fn read_signature(in_buffer: &mut ReadBuffer) -> ReadSignature {
        match in_buffer.remaining() {
            0..=7 => {
                let mut bytes = [0u8; size_of::<u64>()];
                let read = in_buffer.read(Self::signature_significant_bytes());
                bytes[..read.len()].copy_from_slice(read);
                ReadSignature::new(u64::from_le_bytes(bytes))
            }
            _ => {
                let bytes = in_buffer.read_u64_le();
                in_buffer.rewind(BYTE_SIZE_U16);
                ReadSignature::new(bytes & 0x0000ffffffffffff_u64)
            }
        }
    }
}
