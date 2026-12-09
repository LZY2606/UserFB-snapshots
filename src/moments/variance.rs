/// Estimate the arithmetic mean and the variance of a sequence of numbers
/// ("population").
///
/// This can be used to estimate the standard error of the mean.
///
///
/// ## Example
///
/// ```
/// use average::Variance;
///
/// let a: Variance = (1..6).map(f64::from).collect();
/// println!("The mean is {} ± {}.", a.mean(), a.error());
/// ```
#[derive(Debug, Clone)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize))]
pub struct Variance {
    /// Estimator of average.
    avg: Mean,
    /// Intermediate sum of squares for calculating the variance, in units of
    /// `scale`.
    sum_2: f64,
    /// Power of two in which the deviations from the mean are accumulated.
    ///
    /// Keeping the accumulated sums close to one avoids underflow and overflow
    /// of the higher powers for samples with a very small or very large spread.
    scale: f64,
}

/// Return `2^e` as an `f64`.
///
/// The exponent range covers every finite `f64` power of two, including the
/// subnormal ones. Out-of-range exponents saturate to infinity or zero.
#[inline]
fn pow2i(e: i32) -> f64 {
    if e >= 0 {
        if e >= 1024 {
            f64::INFINITY
        } else {
            f64::from_bits((1023 + e as u64) << 52)
        }
    } else {
        let k = -e;
        if k > 1074 {
            0.0
        } else if k <= 1022 {
            // Normal power of two: 2^-k.
            f64::from_bits((1023 - k as u64) << 52)
        } else {
            // Subnormal power of two: 2^-k = (1 << (1074 - k)) * 2^-1074.
            f64::from_bits(1u64 << (1074 - k))
        }
    }
}

/// Return `floor(log2(|x|))` for a finite, nonzero `x`.
#[inline]
fn floor_log2(x: f64) -> i32 {
    let bits = x.to_bits();
    let exponent = ((bits >> 52) & 0x7ff) as i32;
    if exponent != 0 {
        exponent - 1023
    } else {
        // Subnormal: x = mantissa * 2^-1074.
        let mantissa = bits & ((1u64 << 52) - 1);
        debug_assert_ne!(mantissa, 0);
        -1074 + (63 - mantissa.leading_zeros()) as i32
    }
}

/// Return the smallest power of two strictly greater than `|x|`.
///
/// `x` must be finite and nonzero. This is a constant-time bit operation, so
/// the cost does not grow with the magnitude of `x` (which mattered for
/// weights around `1e-270` or `1e270`; the previous implementation walked
/// powers of two in a loop, taking hundreds of iterations per observation at
/// `1e-120`).
#[inline]
fn binade_unit(x: f64) -> f64 {
    let bits = x.abs().to_bits();
    let exponent = (bits >> 52) & 0x7ff;
    if exponent != 0 {
        // For a normal `a`, `floor(log2 a) = exponent - 1023`; the next power
        // of two strictly above `a` therefore has biased exponent `exponent + 1`
        // (this also gives `2 * a` when `a` is itself a power of two).
        f64::from_bits((exponent + 1) << 52)
    } else {
        // Subnormal inputs are far outside the supported scale range; handle
        // them with the general exponent arithmetic.
        pow2i(floor_log2(x.abs()) + 1)
    }
}

/// Convert an accumulated moment of order `p` from `old_scale` units to
/// `new_scale` units.
///
/// Both scales are powers of two, so `r = old_scale / new_scale` is an exact
/// power of two and the conversion factor is `r^p`.
///
/// The zero-sum early return is essential: when the estimator starts at the
/// default scale `1` and the first observation is around `1e-120` (or
/// `1e-270`), `r` is around `2^394` (or `2^897`) and materializing `r^p`
/// overflows to infinity; multiplying the still-zero sum by that infinity
/// would yield `NaN` and poison every later moment. A zero sum has nothing to
/// convert, so it is left untouched. For nonzero sums the scale ratios that
/// occur between real observations/shards stay in the representable range for
/// the supported scale interval.
#[inline]
fn rescale_moment(sum: f64, old_scale: f64, new_scale: f64, p: i32) -> f64 {
    if sum == 0.0 {
        return sum;
    }
    let r = old_scale / new_scale;
    match p {
        2 => sum * (r * r),
        3 => {
            let r2 = r * r;
            sum * (r2 * r)
        }
        4 => {
            let r2 = r * r;
            sum * (r2 * r2)
        }
        _ => unreachable!("moments up to order 4 are used"),
    }
}

impl Variance {
    /// Create a new variance estimator.
    #[inline]
    pub fn new() -> Variance {
        Variance { avg: Mean::new(), sum_2: 0., scale: 1. }
    }

    /// Increment the sample size.
    ///
    /// This does not update anything else.
    #[inline]
    fn increment(&mut self) {
        self.avg.increment();
    }

    /// Express the accumulated sums in units of `scale`.
    #[inline]
    fn rescale(&mut self, scale: f64) {
        if self.scale == scale {
            return;
        }
        self.sum_2 = rescale_moment(self.sum_2, self.scale, scale, 2);
        self.scale = scale;
    }

    /// Return the unit in which the deviations are accumulated.
    #[cfg(any(feature = "std", feature = "libm"))]
    #[inline]
    fn scale(&self) -> f64 {
        self.scale
    }

    /// Add an observation given an already calculated difference from the mean
    /// divided by the number of samples (`delta_n`), and the same quantity in
    /// units of `scale` (`u_n`), assuming the inner count of the sample size
    /// was already updated.
    #[inline]
    fn add_inner(&mut self, delta_n: f64, u_n: f64) {
        // This algorithm introduced by Welford in 1962 trades numerical
        // stability for a division inside the loop.
        //
        // See https://en.wikipedia.org/wiki/Algorithms_for_calculating_variance.
        let n = self.avg.len().to_f64().unwrap();
        self.avg.add_inner(delta_n);
        self.sum_2 += u_n * u_n * n * (n - 1.);
    }

    /// Determine whether the sample is empty.
    #[inline]
    pub fn is_empty(&self) -> bool {
        self.avg.is_empty()
    }

    /// Estimate the mean of the population.
    ///
    /// Returns NaN for an empty sample.
    #[inline]
    pub fn mean(&self) -> f64 {
        self.avg.mean()
    }

    /// Return the sample size.
    #[inline]
    pub fn len(&self) -> u64 {
        self.avg.len()
    }

    /// Calculate the sample variance.
    ///
    /// This is an unbiased estimator of the variance of the population.
    ///
    /// Returns NaN for samples of size 1 or less.
    #[inline]
    pub fn sample_variance(&self) -> f64 {
        if self.avg.len() < 2 {
            return f64::NAN;
        }
        self.sum_2 / (self.avg.len() - 1).to_f64().unwrap() * self.scale * self.scale
    }

    /// Calculate the biased population variance.
    ///
    /// This is a biased estimator of the variance of the population.
    ///
    /// Returns NaN for an empty sample.
    #[inline]
    pub fn population_variance(&self) -> f64 {
        let n = self.avg.len();
        if n == 0 {
            return f64::NAN;
        }
        self.sum_2 / n.to_f64().unwrap() * self.scale * self.scale
    }

    /// Estimate the variance of the mean of the population.
    ///
    /// Returns NaN for an empty sample.
    #[inline]
    pub fn variance_of_mean(&self) -> f64 {
        let n = self.avg.len();
        if n == 0 {
            return f64::NAN;
        }
        if n == 1 {
            return 0.;
        }
        self.sample_variance() / n.to_f64().unwrap()
    }

    /// Estimate the standard error of the mean of the population.
    ///
    /// Returns NaN for an empty sample.
    #[cfg(any(feature = "std", feature = "libm"))]
    #[inline]
    pub fn error(&self) -> f64 {
        num_traits::Float::sqrt(self.variance_of_mean())
    }

}

impl core::default::Default for Variance {
    fn default() -> Variance {
        Variance::new()
    }
}

impl Estimate for Variance {
    #[inline]
    fn add(&mut self, sample: f64) {
        self.increment();
        let delta = sample - self.avg.mean();
        if delta != 0. {
            let unit = binade_unit(delta);
            if unit != self.scale {
                self.rescale(unit);
            }
        }
        let n = self.len().to_f64().unwrap();
        self.add_inner(delta / n, delta / self.scale / n);
    }

    #[inline]
    fn estimate(&self) -> f64 {
        self.population_variance()
    }
}

impl Merge for Variance {
    /// Merge another sample into this one.
    ///
    ///
    /// ## Example
    ///
    /// ```
    /// use average::{Variance, Merge};
    ///
    /// let sequence: &[f64] = &[1., 2., 3., 4., 5., 6., 7., 8., 9.];
    /// let (left, right) = sequence.split_at(3);
    /// let avg_total: Variance = sequence.iter().collect();
    /// let mut avg_left: Variance = left.iter().collect();
    /// let avg_right: Variance = right.iter().collect();
    /// avg_left.merge(&avg_right);
    /// assert_eq!(avg_total.mean(), avg_left.mean());
    /// assert_eq!(avg_total.sample_variance(), avg_left.sample_variance());
    /// ```
    #[inline]
    fn merge(&mut self, other: &Variance) {
        if other.is_empty() {
            return;
        }
        if self.is_empty() {
            *self = other.clone();
            return;
        }
        // This algorithm was proposed by Chan et al. in 1979.
        //
        // See https://en.wikipedia.org/wiki/Algorithms_for_calculating_variance.
        let scale = if self.scale < other.scale { other.scale } else { self.scale };
        self.rescale(scale);
        let mut other = other.clone();
        other.rescale(scale);
        let len_self = self.len().to_f64().unwrap();
        let len_other = other.len().to_f64().unwrap();
        let len_total = len_self + len_other;
        let delta = (other.mean() - self.mean()) / scale;
        self.avg.merge(&other.avg);
        self.sum_2 += other.sum_2 + delta * delta * len_self * len_other / len_total;
    }
}

impl_from_iterator!(Variance);
impl_from_par_iterator!(Variance);
impl_extend!(Variance);
