use std::{cmp, mem, ops};

use crate::stats::compare;
use crate::stats::float::Float;
use crate::stats::rand_util::{chunk_seed, SeedHasher, UNIVARIATE_STREAM};
use crate::stats::resample_chunks;
use crate::stats::tuple::{Tuple, TupledDistributionsBuilder};
use crate::stats::univariate::percentiles::percentile_of_sorted;
use crate::stats::univariate::Percentiles;
use crate::stats::univariate::Resamples;
#[cfg(feature = "rayon")]
use rayon::prelude::*;

/// A collection of data points drawn from a population
///
/// Invariants:
///
/// - The sample contains at least 2 data points
/// - The sample contains no `NaN`s
#[repr(transparent)]
pub struct Sample<A>([A]);

// TODO(rust-lang/rfcs#735) move this `impl` into a private percentiles module
impl<A> Sample<A>
where
    A: Float,
{
    /// Creates a new sample from an existing slice
    ///
    /// # Panics
    ///
    /// Panics if `slice` contains any `NaN` or if `slice` has less than two elements
    #[allow(clippy::new_ret_no_self)]
    pub fn new(slice: &[A]) -> &Sample<A> {
        assert!(slice.len() > 1 && slice.iter().all(|x| !x.is_nan()));

        unsafe { mem::transmute(slice) }
    }

    /// Returns the biggest element in the sample
    ///
    /// - Time: `O(length)`
    pub fn max(&self) -> A {
        let mut elems = self.iter();

        match elems.next() {
            Some(&head) => elems.fold(head, |a, &b| a.max(b)),
            // NB `unreachable!` because `Sample` is guaranteed to have at least one data point
            None => unreachable!(),
        }
    }

    /// Returns the arithmetic average of the sample
    ///
    /// - Time: `O(length)`
    pub fn mean(&self) -> A {
        let n = self.len();

        self.sum() / A::cast(n)
    }

    /// Returns the median absolute deviation
    ///
    /// The `median` can be optionally passed along to speed up (2X) the computation
    ///
    /// - Time: `O(length)`
    /// - Memory: `O(length)`
    pub fn median_abs_dev(&self, median: Option<A>) -> A
    where
        usize: cast::From<A, Output = Result<usize, cast::Error>>,
    {
        let median = median.unwrap_or_else(|| self.percentiles().median());

        // NB Although this operation can be SIMD accelerated, the gain is negligible because the
        // bottle neck is the sorting operation which is part of the computation of the median
        let abs_devs = self.iter().map(|&x| (x - median).abs()).collect::<Vec<_>>();

        let abs_devs: &Self = Self::new(&abs_devs);

        abs_devs.percentiles().median() * A::cast(1.4826)
    }

    /// Returns the median absolute deviation as a percentage of the median
    ///
    /// - Time: `O(length)`
    /// - Memory: `O(length)`
    pub fn median_abs_dev_pct(&self) -> A
    where
        usize: cast::From<A, Output = Result<usize, cast::Error>>,
    {
        let _100 = A::cast(100);
        let median = self.percentiles().median();
        let mad = self.median_abs_dev(Some(median));

        (mad / median) * _100
    }

    /// Returns the smallest element in the sample
    ///
    /// - Time: `O(length)`
    pub fn min(&self) -> A {
        let mut elems = self.iter();

        match elems.next() {
            Some(&elem) => elems.fold(elem, |a, &b| a.min(b)),
            // NB `unreachable!` because `Sample` is guaranteed to have at least one data point
            None => unreachable!(),
        }
    }

    /// Returns a "view" into the percentiles of the sample
    ///
    /// This "view" makes consecutive computations of percentiles much faster (`O(1)`)
    ///
    /// - Time: `O(N log N) where N = length`
    /// - Memory: `O(length)`
    pub fn percentiles(&self) -> Percentiles<A>
    where
        usize: cast::From<A, Output = Result<usize, cast::Error>>,
    {
        let mut v = self.to_vec().into_boxed_slice();
        #[cfg(feature = "rayon")]
        v.par_sort_unstable_by(compare);
        #[cfg(not(feature = "rayon"))]
        v.sort_unstable_by(compare);

        // NB :-1: to intra-crate privacy rules
        unsafe { mem::transmute(v) }
    }

    /// Returns the percentile at `p`% of the sample, using `scratch` as a
    /// reusable buffer to avoid allocating.
    ///
    /// The result is identical to `self.percentiles().at(p)`; `scratch` is
    /// clobbered in the process.
    pub(crate) fn percentile_with_scratch(&self, p: A, scratch: &mut Vec<A>) -> A
    where
        usize: cast::From<A, Output = Result<usize, cast::Error>>,
    {
        scratch.clear();
        scratch.extend_from_slice(self);
        scratch.sort_unstable_by(compare);

        percentile_of_sorted(scratch, p)
    }

    /// Returns the median absolute deviation of the sample, using `scratch`
    /// as a reusable buffer to avoid allocating.
    ///
    /// The result is identical to `self.median_abs_dev(Some(median))`;
    /// `scratch` is clobbered in the process.
    pub(crate) fn median_abs_dev_with_scratch(&self, median: A, scratch: &mut Vec<A>) -> A
    where
        usize: cast::From<A, Output = Result<usize, cast::Error>>,
    {
        scratch.clear();
        scratch.extend(self.iter().map(|&x| (x - median).abs()));
        scratch.sort_unstable_by(compare);

        percentile_of_sorted(scratch, A::cast(50)) * A::cast(1.4826)
    }

    /// Returns the standard deviation of the sample
    ///
    /// The `mean` can be optionally passed along to speed up (2X) the computation
    ///
    /// - Time: `O(length)`
    pub fn std_dev(&self, mean: Option<A>) -> A {
        self.var(mean).sqrt()
    }

    /// Returns the standard deviation as a percentage of the mean
    ///
    /// - Time: `O(length)`
    pub fn std_dev_pct(&self) -> A {
        let _100 = A::cast(100);
        let mean = self.mean();
        let std_dev = self.std_dev(Some(mean));

        (std_dev / mean) * _100
    }

    /// Returns the sum of all the elements of the sample
    ///
    /// - Time: `O(length)`
    pub fn sum(&self) -> A {
        crate::stats::sum(self)
    }

    /// Returns the t score between these two samples
    ///
    /// - Time: `O(length)`
    pub fn t(&self, other: &Sample<A>) -> A {
        let (x_bar, y_bar) = (self.mean(), other.mean());
        let (s2_x, s2_y) = (self.var(Some(x_bar)), other.var(Some(y_bar)));
        let n_x = A::cast(self.len());
        let n_y = A::cast(other.len());
        let num = x_bar - y_bar;
        let den = (s2_x / n_x + s2_y / n_y).sqrt();

        num / den
    }

    /// Returns the variance of the sample
    ///
    /// The `mean` can be optionally passed along to speed up (2X) the computation
    ///
    /// - Time: `O(length)`
    pub fn var(&self, mean: Option<A>) -> A {
        use std::ops::Add;

        let mean = mean.unwrap_or_else(|| self.mean());
        let slice = self;

        let sum = slice
            .iter()
            .map(|&x| (x - mean).powi(2))
            .fold(A::cast(0), Add::add);

        sum / A::cast(slice.len() - 1)
    }

    // TODO Remove the `T` parameter in favor of `S::Output`
    /// Returns the bootstrap distributions of the parameters estimated by the 1-sample statistic
    ///
    /// - Multi-threaded
    /// - Time: `O(nresamples)`
    /// - Memory: `O(nresamples)`
    pub fn bootstrap<T, S>(&self, nresamples: usize, statistic: S) -> T::Distributions
    where
        S: Fn(&Sample<A>) -> T + Sync,
        T: Tuple + Send,
        T::Distributions: Send,
        T::Builder: Send,
    {
        let (chunk_count, per_chunk) = resample_chunks(nresamples);
        let base_seed = SeedHasher::new(UNIVARIATE_STREAM).write(self).finish();

        let chunk = |i: usize| {
            let start = i * per_chunk;
            let end = cmp::min(start + per_chunk, nresamples);

            let mut resamples = Resamples::new(self, chunk_seed(base_seed, i));
            let mut sub_distributions: T::Builder = TupledDistributionsBuilder::new(end - start);

            for _ in start..end {
                sub_distributions.push(statistic(resamples.next()));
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

    #[cfg(test)]
    pub fn iqr(&self) -> A
    where
        usize: cast::From<A, Output = Result<usize, cast::Error>>,
    {
        self.percentiles().iqr()
    }

    #[cfg(test)]
    pub fn median(&self) -> A
    where
        usize: cast::From<A, Output = Result<usize, cast::Error>>,
    {
        self.percentiles().median()
    }
}

impl<A> ops::Deref for Sample<A> {
    type Target = [A];

    fn deref(&self) -> &[A] {
        &self.0
    }
}

#[cfg(test)]
mod test {
    use quickcheck::quickcheck;
    use quickcheck::TestResult;

    use crate::stats::univariate::Sample;

    quickcheck! {
        // The scratch-based percentile must be bitwise identical to the
        // allocating `percentiles().at(p)`
        fn percentile_with_scratch(size: u8, start: u8) -> TestResult {
            let size = size as usize;
            let start = start as usize;
            if let Some(v) = crate::stats::test::vec::<f64>(size, start) {
                let sample = Sample::new(&v[start..]);
                let percentiles = sample.percentiles();
                let mut scratch = Vec::new();

                TestResult::from_bool(
                    [0.0, 2.5, 25.0, 50.0, 75.0, 97.5, 100.0]
                        .iter()
                        .all(|&p| {
                            let expected = percentiles.at(p);
                            let actual = sample.percentile_with_scratch(p, &mut scratch);
                            actual.to_bits() == expected.to_bits()
                        }),
                )
            } else {
                TestResult::discard()
            }
        }
    }

    quickcheck! {
        // The scratch-based MAD must be bitwise identical to
        // `median_abs_dev`
        fn median_abs_dev_with_scratch(size: u8, start: u8) -> TestResult {
            let size = size as usize;
            let start = start as usize;
            if let Some(v) = crate::stats::test::vec::<f64>(size, start) {
                let sample = Sample::new(&v[start..]);
                let median = sample.percentiles().median();
                let expected = sample.median_abs_dev(Some(median));
                let mut scratch = Vec::new();
                let actual = sample.median_abs_dev_with_scratch(median, &mut scratch);

                TestResult::from_bool(actual.to_bits() == expected.to_bits())
            } else {
                TestResult::discard()
            }
        }
    }

    #[test]
    fn bootstrap_is_reproducible() {
        // Bootstrapping the same sample twice must produce identical
        // distributions
        let v: Vec<f64> = (0..100).map(|i| (i * i) as f64).collect();
        let sample = Sample::new(&v);

        let first = sample.bootstrap(1000, |s| (s.mean(), s.std_dev(None)));
        let second = sample.bootstrap(1000, |s| (s.mean(), s.std_dev(None)));

        assert!(first
            .0
            .iter()
            .map(|&x| x.to_bits())
            .eq(second.0.iter().map(|&x| x.to_bits())));
        assert!(first
            .1
            .iter()
            .map(|&x| x.to_bits())
            .eq(second.1.iter().map(|&x| x.to_bits())));
    }
}
