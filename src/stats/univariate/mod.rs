//! Univariate analysis

mod bootstrap;
mod percentiles;
mod resamples;
mod sample;

pub mod kde;
pub mod mixed;
pub mod outliers;

use crate::stats::float::Float;
use crate::stats::rand_util::{chunk_seed, SeedHasher, TWO_SAMPLE_STREAM_A, TWO_SAMPLE_STREAM_B};
use crate::stats::resample_chunks;
use crate::stats::tuple::{Tuple, TupledDistributionsBuilder};
#[cfg(feature = "rayon")]
use rayon::prelude::*;
use std::cmp;

use self::resamples::Resamples;

pub use self::percentiles::Percentiles;
pub use self::sample::Sample;

/// Performs a two-sample bootstrap
///
/// - Multithreaded
/// - Time: `O(nresamples)`
/// - Memory: `O(nresamples)`
#[allow(clippy::cast_lossless)]
pub fn bootstrap<A, B, T, S>(
    a: &Sample<A>,
    b: &Sample<B>,
    nresamples: usize,
    statistic: S,
) -> T::Distributions
where
    A: Float,
    B: Float,
    S: Fn(&Sample<A>, &Sample<B>) -> T + Sync,
    T: Tuple + Send,
    T::Distributions: Send,
    T::Builder: Send,
{
    let (chunk_count, per_chunk) = resample_chunks(nresamples);
    let a_seed = SeedHasher::new(TWO_SAMPLE_STREAM_A).write(a).finish();
    let b_seed = SeedHasher::new(TWO_SAMPLE_STREAM_B).write(b).finish();

    let chunk = |i: usize| {
        let start = i * per_chunk;
        let end = cmp::min(start + per_chunk, nresamples);

        let mut a_resamples = Resamples::new(a, chunk_seed(a_seed, i));
        let mut b_resamples = Resamples::new(b, chunk_seed(b_seed, i));
        let mut sub_distributions: T::Builder = TupledDistributionsBuilder::new(end - start);

        for _ in start..end {
            sub_distributions.push(statistic(a_resamples.next(), b_resamples.next()));
        }
        sub_distributions
    };

    #[cfg(feature = "rayon")]
    let chunks: Vec<T::Builder> = (0..chunk_count).into_par_iter().map(chunk).collect();
    #[cfg(not(feature = "rayon"))]
    let chunks: Vec<T::Builder> = (0..chunk_count).map(chunk).collect();

    let mut distributions = T::Builder::new(nresamples);
    for mut chunk in chunks {
        distributions.extend(&mut chunk);
    }
    distributions.complete()
}
