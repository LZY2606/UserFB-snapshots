/// Estimate the arithmetic mean, the variance, the skewness and the kurtosis of
/// a sequence of numbers ("population").
///
/// This can be used to estimate the standard error of the mean.
#[derive(Debug, Clone)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize))]
pub struct Kurtosis {
    /// Estimator of mean, variance and skewness.
    avg: Skewness,
    /// Intermediate sum of terms to the fourth for calculating the kurtosis.
    sum_4: f64,
}

impl Kurtosis {
    /// Create a new kurtosis estimator.
    #[inline]
    pub fn new() -> Kurtosis {
        Kurtosis {
            avg: Skewness::new(),
            sum_4: 0.,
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
        let u_n_sq = u_n*u_n;
        self.sum_4 += term * u_n_sq * (n*n - 3.*n + 3.)
            + 6. * u_n_sq * self.avg.avg.sum_2
            - 4. * u_n * self.avg.sum_3;
        self.avg.add_inner(delta_n, u, u_n);
    }

    /// Express the accumulated sums in units of `scale`.
    #[inline]
    fn rescale(&mut self, scale: f64) {
        if self.avg.scale() == scale {
            return;
        }
        self.sum_4 = rescale_moment(self.sum_4, self.avg.scale(), scale, 4);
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
        self.avg.error_mean()
    }

    /// Estimate the skewness of the population.
    ///
    /// Returns NaN for an empty sample.
    #[inline]
    pub fn skewness(&self) -> f64 {
        self.avg.skewness()
    }

    /// Estimate the excess kurtosis of the population.
    ///
    /// Returns NaN for an empty sample.
    #[inline]
    pub fn kurtosis(&self) -> f64 {
        if self.is_empty() {
            return f64::NAN;
        }
        let sum_2 = self.avg.avg.sum_2;
        if self.sum_4 == 0. || sum_2 == 0. {
            return 0.;
        }
        let n = self.len().to_f64().unwrap();
        // g_2 = n * sum_4 / sum_2^2 - 3. The two divisions keep the
        // intermediate values bounded instead of forming `sum_2 * sum_2`.
        n * ((self.sum_4 / sum_2) / sum_2) - 3.
    }

    /// Calculate the sample skewness.
    ///
    /// This is the adjusted Fisher-Pearson standardized moment coefficient.
    ///
    /// Returns NaN for samples of size 2 or less.
    #[inline]
    pub fn sample_skewness(&self) -> f64 {
        self.avg.sample_skewness()
    }

    /// Calculate the sample excess kurtosis.
    ///
    /// This is the bias-corrected estimator of the excess kurtosis.
    ///
    /// Returns NaN for samples of size 3 or less.
    #[inline]
    pub fn sample_excess_kurtosis(&self) -> f64 {
        if self.len() < 4 {
            return f64::NAN;
        }
        let n = self.len().to_f64().unwrap();
        let sum_2 = self.avg.avg.sum_2;
        if sum_2 == 0. {
            return 0.;
        }
        // G_2 = (n-1)/((n-2)(n-3)) * ((n+1)*g_2 + 6)
        // where g_2 = m_4/m_2^2 - 3 is the biased excess kurtosis,
        // and m_4/m_2^2 = n*sum_4/sum_2^2.
        let g_2 = n * ((self.sum_4 / sum_2) / sum_2) - 3.;
        (n - 1.) / ((n - 2.) * (n - 3.)) * ((n + 1.) * g_2 + 6.)
    }

}

impl core::default::Default for Kurtosis {
    fn default() -> Kurtosis {
        Kurtosis::new()
    }
}

impl Estimate for Kurtosis {
    #[inline]
    fn add(&mut self, x: f64) {
        let delta = x - self.avg.avg.avg.avg;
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
        self.kurtosis()
    }
}

impl Merge for Kurtosis {
    #[inline]
    fn merge(&mut self, other: &Kurtosis) {
        if other.is_empty() {
            return;
        }
        if self.is_empty() {
            *self = other.clone();
            return;
        }
        // Align both estimators to the coarser (larger) power-of-two unit.
        // Every cross-term below must read the *aligned* sums of `other`;
        // using its unscaled fields would mix units whenever the shards have
        // different scales and corrupt the fourth moment.
        let scale = if self.scale() < other.scale() { other.scale() } else { self.scale() };
        self.rescale(scale);
        let mut aligned = other.clone();
        aligned.rescale(scale);
        let len_self = self.len().to_f64().unwrap();
        let len_other = aligned.len().to_f64().unwrap();
        let len_total = len_self + len_other;
        let delta = (aligned.mean() - self.mean()) / scale;
        let delta_n = delta / len_total;
        let delta_n_sq = delta_n * delta_n;
        self.sum_4 += aligned.sum_4
            + delta * delta_n*delta_n_sq * len_self*len_other
              * (len_self*len_self - len_self*len_other + len_other*len_other)
            + 6.*delta_n_sq * (len_self*len_self * aligned.avg.avg.sum_2 + len_other*len_other * self.avg.avg.sum_2)
            + 4.*delta_n * (len_self * aligned.avg.sum_3 - len_other * self.avg.sum_3);
        self.avg.merge(&aligned.avg);
    }
}

impl_from_iterator!(Kurtosis);
impl_from_par_iterator!(Kurtosis);
impl_extend!(Kurtosis);
