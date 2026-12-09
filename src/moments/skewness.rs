use num_traits::Float;

/// Estimate the arithmetic mean, the variance and the skewness of a sequence of
/// numbers ("population").
///
/// This can be used to estimate the standard error of the mean.
#[derive(Debug, Clone)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize))]
pub struct Skewness {
    /// Estimator of mean and variance.
    avg: MeanWithError,
    /// Intermediate sum of cubes for calculating the skewness.
    sum_3: f64,
}

impl Skewness {
    /// Create a new skewness estimator.
    #[inline]
    pub fn new() -> Skewness {
        Skewness {
            avg: MeanWithError::new(),
            sum_3: 0.,
        }
    }

    /// Increment the sample size.
    ///
    /// This does not update anything else.
    #[inline]
    fn increment(&mut self) {
        self.avg.increment();
    }

    /// Add an observation given an already calculated difference from the mean
    /// divided by the number of samples (`delta_n`), and the difference from the
    /// mean and that quantity in units of `scale` (`u` and `u_n`), assuming the
    /// inner count of the sample size was already updated.
    ///
    /// This is useful for avoiding unnecessary divisions in the inner loop.
    #[inline]
    fn add_inner(&mut self, delta_n: f64, u: f64, u_n: f64) {
        // This algorithm was suggested by Terriberry.
        //
        // See https://en.wikipedia.org/wiki/Algorithms_for_calculating_variance.
        let n = self.len().to_f64().unwrap();
        let term = u * u_n * (n - 1.);
        self.sum_3 += term * u_n * (n - 2.)
            - 3.*u_n * self.avg.sum_2;
        self.avg.add_inner(delta_n, u_n);
    }

    /// Express the accumulated sums in units of `scale`.
    #[inline]
    fn rescale(&mut self, scale: f64) {
        if self.avg.scale() == scale {
            return;
        }
        self.sum_3 = rescale_moment(self.sum_3, self.avg.scale(), scale, 3);
        self.avg.rescale(scale);
    }

    /// Return the unit in which the deviations are accumulated.
    #[inline]
    fn scale(&self) -> f64 {
        self.avg.scale()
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
        self.avg.sample_variance()
    }

    /// Calculate the biased population variance.
    ///
    /// This is a biased estimator of the variance of the population.
    ///
    /// Returns NaN for an empty sample.
    #[inline]
    pub fn population_variance(&self) -> f64 {
        self.avg.population_variance()
    }

    /// Estimate the standard error of the mean of the population.
    #[inline]
    pub fn error_mean(&self) -> f64 {
        self.avg.error()
    }

    /// Estimate the skewness of the population.
    ///
    /// Returns NaN for an empty sample.
    #[inline]
    pub fn skewness(&self) -> f64 {
        if self.is_empty() {
            return f64::NAN;
        }
        let sum_2 = self.avg.sum_2;
        if sum_2 == 0. || self.sum_3 == 0. {
            return 0.;
        }
        let n = self.len().to_f64().unwrap();
        // g_1 = sqrt(n) * sum_3 / sum_2^(3/2). The grouping below keeps the
        // intermediate values bounded even when the normalized sums are large.
        Float::sqrt(n) * (self.sum_3 / sum_2) / Float::sqrt(sum_2)
    }

    /// Calculate the sample skewness.
    ///
    /// This is the adjusted Fisher-Pearson standardized moment coefficient,
    /// the same bias-corrected estimator used by Excel, SAS, and most other
    /// statistical packages.
    ///
    /// Returns NaN for samples of size 2 or less.
    #[inline]
    pub fn sample_skewness(&self) -> f64 {
        if self.len() < 3 {
            return f64::NAN;
        }
        let n = self.len().to_f64().unwrap();
        let sum_2 = self.avg.sum_2;
        if sum_2 == 0. {
            return 0.;
        }
        // Adjusted Fisher-Pearson standardized moment coefficient:
        // G_1 = sqrt(n*(n-1)) / (n-2) * m_3 / m_2^{3/2}
        // where m_p = sum_p / n are the biased central moments.
        // Since skewness() = sqrt(n) * sum_3 / sum_2^{3/2} = m_3 / m_2^{3/2},
        // this is equivalent to sqrt(n*(n-1)) / (n-2) * skewness().
        let skewness = Float::sqrt(n) * (self.sum_3 / sum_2) / Float::sqrt(sum_2);
        Float::sqrt(n * (n - 1.)) / (n - 2.) * skewness
    }
}

impl Default for Skewness {
    fn default() -> Skewness {
        Skewness::new()
    }
}

impl Estimate for Skewness {
    #[inline]
    fn add(&mut self, x: f64) {
        let delta = x - self.avg.avg.avg;
        self.increment();
        if delta != 0. {
            let unit = binade_unit(delta);
            if unit != self.scale() {
                self.rescale(unit);
            }
        }
        let n = self.len().to_f64().unwrap();
        let u = delta / self.scale();
        self.add_inner(delta/n, u, u/n);
    }

    #[inline]
    fn estimate(&self) -> f64 {
        self.skewness()
    }
}

impl Merge for Skewness {
    #[inline]
    fn merge(&mut self, other: &Skewness) {
        if other.is_empty() {
            return;
        }
        if self.is_empty() {
            *self = other.clone();
            return;
        }
        let scale = if self.scale() < other.scale() { other.scale() } else { self.scale() };
        self.rescale(scale);
        let mut other = other.clone();
        other.rescale(scale);
        let len_self = self.len().to_f64().unwrap();
        let len_other = other.len().to_f64().unwrap();
        let len_total = len_self + len_other;
        let delta = (other.mean() - self.mean()) / scale;
        let delta_n = delta / len_total;
        self.sum_3 += other.sum_3
            + delta*delta_n*delta_n * len_self*len_other*(len_self - len_other)
            + 3.*delta_n * (len_self * other.avg.sum_2 - len_other * self.avg.sum_2);
        self.avg.merge(&other.avg);
    }
}

impl_from_iterator!(Skewness);
impl_from_par_iterator!(Skewness);
impl_extend!(Skewness);
