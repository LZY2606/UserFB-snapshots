//! Mixed bootstrap

use crate::stats::float::Float;
use crate::stats::rand_util::{chunk_seed, SeedHasher, MIXED_STREAM};
use crate::stats::resample_chunks;
use crate::stats::tuple::{Tuple, TupledDistributionsBuilder};
use crate::stats::univariate::Resamples;
use crate::stats::univariate::Sample;
#[cfg(feature = "rayon")]
use rayon::prelude::*;
use std::cmp;

/// Performs a *mixed* two-sample bootstrap
pub fn bootstrap<A, T, S>(
    a: &Sample<A>,
    b: &Sample<A>,
    nresamples: usize,
    statistic: S,
) -> T::Distributions
where
    A: Float,
    S: Fn(&Sample<A>, &Sample<A>) -> T + Sync,
    T: Tuple + Send,
    T::Distributions: Send,
    T::Builder: Send,
{
    let n_a = a.len();
    let n_b = b.len();
    let mut c = Vec::with_capacity(n_a + n_b);
    c.extend_from_slice(a);
    c.extend_from_slice(b);
    let c = Sample::new(&c);

    let (chunk_count, per_chunk) = resample_chunks(nresamples);
    let base_seed = SeedHasher::new(MIXED_STREAM).write(c).finish();

    let chunk = |i: usize| {
        let start = i * per_chunk;
        let end = cmp::min(start + per_chunk, nresamples);

        let mut resamples = Resamples::new(c, chunk_seed(base_seed, i));
        let mut sub_distributions: T::Builder = TupledDistributionsBuilder::new(end - start);

        for _ in start..end {
            let resample = resamples.next();
            let a: &Sample<A> = Sample::new(&resample[..n_a]);
            let b: &Sample<A> = Sample::new(&resample[n_a..]);

            sub_distributions.push(statistic(a, b));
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
