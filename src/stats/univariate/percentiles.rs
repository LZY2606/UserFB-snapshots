use crate::stats::float::Float;
use cast::usize;

/// Computes the percentile at `p`% of an already sorted slice.
///
/// This is the same interpolation that `Percentiles::at` uses; it is exposed
/// within the crate so that percentiles can be computed on reusable scratch
/// buffers without allocating a `Percentiles`.
///
/// Safety:
///
/// - Make sure that `p` is in the range `[0, 100]`
/// - Make sure that `sorted` is non-empty and sorted in ascending order
pub(crate) fn percentile_of_sorted<A>(sorted: &[A], p: A) -> A
where
    A: Float,
    usize: cast::From<A, Output = Result<usize, cast::Error>>,
{
    let _100 = A::cast(100);
    debug_assert!(p >= A::cast(0) && p <= _100);
    debug_assert!(!sorted.is_empty());
    let len = sorted.len() - 1;

    if p == _100 {
        sorted[len]
    } else {
        let rank = (p / _100) * A::cast(len);
        let integer = rank.floor();
        let fraction = rank - integer;
        let n = usize(integer).unwrap();
        let &floor = unsafe { sorted.get_unchecked(n) };
        let &ceiling = unsafe { sorted.get_unchecked(n + 1) };

        floor + (ceiling - floor) * fraction
    }
}

/// A "view" into the percentiles of a sample
pub struct Percentiles<A>(Box<[A]>)
where
    A: Float;

// TODO(rust-lang/rfcs#735) move this `impl` into a private percentiles module
impl<A> Percentiles<A>
where
    A: Float,
    usize: cast::From<A, Output = Result<usize, cast::Error>>,
{
    /// Returns the percentile at `p`%
    ///
    /// Safety:
    ///
    /// - Make sure that `p` is in the range `[0, 100]`
    unsafe fn at_unchecked(&self, p: A) -> A {
        percentile_of_sorted(&self.0, p)
    }

    /// Returns the percentile at `p`%
    ///
    /// # Panics
    ///
    /// Panics if `p` is outside the closed `[0, 100]` range
    pub fn at(&self, p: A) -> A {
        let _0 = A::cast(0);
        let _100 = A::cast(100);

        assert!(p >= _0 && p <= _100);
        assert!(!self.0.is_empty());

        unsafe { self.at_unchecked(p) }
    }

    /// Returns the interquartile range
    pub fn iqr(&self) -> A {
        let q1 = self.at(A::cast(25));
        let q3 = self.at(A::cast(75));

        q3 - q1
    }

    /// Returns the 50th percentile
    pub fn median(&self) -> A {
        self.at(A::cast(50))
    }

    /// Returns the 25th, 50th and 75th percentiles
    pub fn quartiles(&self) -> (A, A, A) {
        (
            self.at(A::cast(25)),
            self.at(A::cast(50)),
            self.at(A::cast(75)),
        )
    }
}
