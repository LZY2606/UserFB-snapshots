use num::{Float, FromPrimitive};
use std::ops::{AddAssign, SubAssign};

use crate::moments::CentralMoments;
use crate::stats::{Revertable, RollableUnivariate, Univariate};
use serde::{Deserialize, Serialize};
/// Running Skew.
/// # Arguments
/// * `bias` - If `false`, then the calculations are corrected for statistical bias.
/// # Examples
/// ```
/// use watermill::skew::Skew;
/// use watermill::stats::Univariate;
/// let data: Vec<f64> = vec![ 0.49671415, -0.1382643 ,  0.64768854,  1.52302986, -0.23415337,-0.23413696];
/// let mut running_skew: Skew<f64> = Skew::default();
/// for x in data.iter(){
///     running_skew.update(*x);
///     println!("Skew value: {}", running_skew.get());
/// }
/// assert_eq!(running_skew.get(), 1.0561156354390309);
/// ```
/// With bias enabled.
/// ```
/// use watermill::skew::Skew;
/// use watermill::stats::Univariate;
/// let data: Vec<f64> = vec![ 0.49671415, -0.1382643 ,  0.64768854,  1.52302986, -0.23415337,-0.23413696];
/// let mut running_skew: Skew<f64> = Skew::new(true);
/// for x in data.iter(){
///     running_skew.update(*x);
///     println!("Skew with bias value: {}", running_skew.get());
/// }
/// assert_eq!(running_skew.get(),0.7712778091518129);
/// ```
/// Missing observations are reported as `NaN` and never poison the accumulators:
/// ```
/// use watermill::skew::Skew;
/// use watermill::stats::{Revertable, Univariate};
/// let mut running_skew: Skew<f64> = Skew::default();
/// running_skew.update(1.0);
/// running_skew.update(f64::NAN);
/// assert!(running_skew.get().is_nan());
/// running_skew.revert(f64::NAN).unwrap();
/// assert_eq!(running_skew.get(), 0.0);
/// ```
/// # References
/// [^1]: [Wikipedia article on algorithms for calculating variance](https://www.wikiwand.com/en/Algorithms_for_calculating_variance#/Covariance)
#[derive(Clone, Copy, Debug, Serialize, Deserialize)]
pub struct Skew<F: Float + FromPrimitive + AddAssign + SubAssign> {
    pub central_moments: CentralMoments<F>,
    pub bias: bool,
}
impl<F: Float + FromPrimitive + AddAssign + SubAssign> Skew<F> {
    pub fn new(bias: bool) -> Self {
        Self {
            central_moments: CentralMoments::new(),
            bias,
        }
    }
}

impl<F> Default for Skew<F>
where
    F: Float + FromPrimitive + AddAssign + SubAssign,
{
    fn default() -> Self {
        Self {
            central_moments: CentralMoments::new(),
            bias: false,
        }
    }
}

impl<F: Float + FromPrimitive + AddAssign + SubAssign> Univariate<F> for Skew<F> {
    fn update(&mut self, x: F) {
        self.central_moments.update(x);
    }
    fn get(&self) -> F {
        // A missing observation is part of the current data: report NaN.
        if self.central_moments.has_missing() {
            return F::nan();
        }
        let n = self.central_moments.count.get();
        let zero = F::from_f64(0.).unwrap();
        // Fewer than two observations have no skew.
        if n < F::from_f64(2.).unwrap() {
            return zero;
        }
        // Two observations have deviations that are exact opposites, so their skew is zero.
        // Using the identity also keeps the result exact after long chains of cancellations.
        if n == F::from_f64(2.).unwrap() {
            return zero;
        }
        // With only a few survivors of many cancellations, rounding noise in `m2`/`m3` is the
        // only possible source of variation when the data is effectively identical: follow
        // the same zero-variance convention as the exact case.
        if self.central_moments.variance_is_negligible() {
            return zero;
        }

        let skew: F = zero
            + n.powf(F::from_f64(0.5).unwrap()) * self.central_moments.m3
                / self.central_moments.m2.powf(F::from_f64(1.5).unwrap());
        if (!self.bias) && n > F::from_f64(2.).unwrap() {
            return ((n - F::from_f64(1.).unwrap()) * n).powf(F::from_f64(0.5).unwrap())
                / (n - F::from_f64(2.).unwrap())
                * skew;
        }
        skew
    }
}

impl<F: Float + FromPrimitive + AddAssign + SubAssign> Revertable<F> for Skew<F> {
    fn revert(&mut self, x: F) -> Result<(), &'static str> {
        self.central_moments.revert(x)
    }
}

impl<F: Float + FromPrimitive + AddAssign + SubAssign> RollableUnivariate<F> for Skew<F> {}
