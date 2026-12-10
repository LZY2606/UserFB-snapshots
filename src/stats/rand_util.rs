use oorandom::Rand64;

use crate::stats::float::Float;

pub type Rng = Rand64;

// Stream identifiers for the different bootstrap procedures. Each procedure
// draws from its own stream so that the resamples used for e.g. the absolute
// statistics and the T distribution are independent.
pub const UNIVARIATE_STREAM: u64 = 0;
pub const TWO_SAMPLE_STREAM_A: u64 = 1;
pub const TWO_SAMPLE_STREAM_B: u64 = 2;
pub const MIXED_STREAM: u64 = 3;
pub const BIVARIATE_STREAM: u64 = 4;

const FNV_OFFSET: u64 = 0xcbf2_9ce4_8422_2325;
const FNV_PRIME: u64 = 0x0000_0100_0000_01b3;

fn fnv1a(mut hash: u64, value: u64) -> u64 {
    for byte in value.to_le_bytes() {
        hash ^= u64::from(byte);
        hash = hash.wrapping_mul(FNV_PRIME);
    }
    hash
}

// SplitMix64-style finalizer
fn mix64(mut z: u64) -> u64 {
    z = (z ^ (z >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
    z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
    z ^ (z >> 31)
}

/// Deterministically derives seeds from the contents of a data set.
///
/// Analyzing the same data always produces the same seed, which makes the
/// bootstrap - and therefore the reported confidence intervals - reproducible
/// from run to run. The `stream` identifier keeps the different bootstrap
/// procedures that run during one analysis independent from each other.
pub struct SeedHasher(u64);

impl SeedHasher {
    pub fn new(stream: u64) -> SeedHasher {
        SeedHasher(fnv1a(FNV_OFFSET, stream))
    }

    pub fn write<A: Float>(&mut self, data: &[A]) -> &mut Self {
        self.0 = fnv1a(self.0, data.len() as u64);
        for &x in data {
            self.0 = fnv1a(self.0, x.to_f64().unwrap_or(0.0).to_bits());
        }
        self
    }

    pub fn finish(&self) -> u128 {
        let hi = mix64(self.0);
        let lo = mix64(self.0 ^ 0x9e37_79b9_7f4a_7c15);
        ((hi as u128) << 64) | u128::from(lo)
    }
}

/// Derives the seed for one chunk of resamples from the base seed of the
/// data set. Seeding each chunk from its index makes the resamples
/// independent of how the chunks are scheduled across threads.
pub fn chunk_seed(base: u128, chunk: usize) -> u128 {
    base ^ (chunk as u128).wrapping_mul(0x9e37_79b9_7f4a_7c15_3f79_6a6f_5f5b_3b1f)
}

pub fn new_rng(seed: u128) -> Rng {
    Rand64::new(seed)
}
