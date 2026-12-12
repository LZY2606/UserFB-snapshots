use num::{Float, FromPrimitive};
use std::ops::{AddAssign, SubAssign};

use crate::moments::CentralMoments;
use crate::stats::{Revertable, RollableUnivariate, Univariate};
use serde::{Deserialize, Serialize};
/// Running Kurtosis.
///
/// The reported value is the excess kurtosis (raw fourth standardized moment minus 3).
/// # Arguments
/// * `bias` - If `false`, then the calculations are corrected for statistical bias.
/// # Examples
/// ```
/// use watermill::kurtosis::Kurtosis;
/// use watermill::stats::Univariate;
/// let data: Vec<f64> = vec![ 0.49671415, -0.1382643 ,  0.64768854,  1.52302986, -0.23415337,-0.23413696];
/// let mut running_kurtosis: Kurtosis<f64> = Kurtosis::default();
/// for x in data.iter(){
///     running_kurtosis.update(*x);
///     println!("Kurtosis value: {}", running_kurtosis.get());
/// }
/// assert_eq!(running_kurtosis.get(), 0.46142635465045007);
/// ```
/// With bias enabled.
/// ```
/// use watermill::kurtosis::Kurtosis;
/// use watermill::stats::Univariate;
/// let data: Vec<f64> = vec![ 0.49671415, -0.1382643 ,  0.64768854,  1.52302986, -0.23415337,-0.23413696];
/// let mut running_kurtosis: Kurtosis<f64> = Kurtosis::new(true);
/// for x in data.iter(){
///     running_kurtosis.update(*x);
///     println!("Kurtosis with bias value: {}", running_kurtosis.get());
/// }
/// assert_eq!(running_kurtosis.get(), -0.6989395355484169);
/// ```
/// Missing observations are reported as `NaN` and never poison the accumulators:
/// ```
/// use watermill::kurtosis::Kurtosis;
/// use watermill::stats::{Revertable, Univariate};
/// let mut running_kurtosis: Kurtosis<f64> = Kurtosis::default();
/// running_kurtosis.update(1.0);
/// running_kurtosis.update(f64::NAN);
/// assert!(running_kurtosis.get().is_nan());
/// running_kurtosis.revert(f64::NAN).unwrap();
/// assert_eq!(running_kurtosis.get(), -3.0);
/// ```
/// # References
/// [^1]: [Wikipedia article on algorithms for calculating variance](https://www.wikiwand.com/en/Algorithms_for_calculating_variance#/Covariance)
#[derive(Clone, Copy, Debug, Serialize, Deserialize)]
pub struct Kurtosis<F: Float + FromPrimitive + AddAssign + SubAssign> {
    pub bias: bool,
    pub central_moments: CentralMoments<F>,
}
impl<F: Float + FromPrimitive + AddAssign + SubAssign> Kurtosis<F> {
    pub fn new(bias: bool) -> Self {
        Self {
            central_moments: CentralMoments::new(),
            bias,
        }
    }
}

impl<F> Default for Kurtosis<F>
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

impl<F: Float + FromPrimitive + AddAssign + SubAssign> Univariate<F> for Kurtosis<F> {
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
        let three = F::from_f64(3.).unwrap();
        // Up to three observations the excess kurtosis is an exact combinatorial identity
        // (one point: -3, two points: -2, three points: -3/2), identical in both bias
        // conventions. Returning it directly also keeps the value exact after long chains
        // of insertions and cancellations.
        if n <= F::from_f64(1.).unwrap() {
            return zero - three;
        }
        if n == F::from_f64(2.).unwrap() {
            return zero - F::from_f64(2.).unwrap();
        }
        if n == F::from_f64(3.).unwrap() {
            return zero - F::from_f64(1.5).unwrap();
        }
        // Near-constant data leaves only rounding noise in the moments; avoid dividing by it.
        // The biased convention is -3, matching the raw-moment-is-zero case. In unbiased mode
        // the historical implementation applied the finite-n correction to that zero raw
        // moment, so that value is kept for n >= 4 (the n <= 3 identities are handled above).
        if self.central_moments.variance_is_negligible() {
            if self.bias {
                return zero - three;
            }
            return zero - three * (n - F::from_f64(1.).unwrap()).powf(F::from_f64(2.).unwrap())
                / ((n - F::from_f64(2.).unwrap()) * (n - F::from_f64(3.).unwrap()));
        }

        let kurtosis: F = zero
            + n * self.central_moments.m4
                / self.central_moments.m2.powf(F::from_f64(2.).unwrap());
        if (!self.bias) && n > F::from_f64(3.).unwrap() {
            return F::from_f64(1.).unwrap()
                / (n - F::from_f64(2.).unwrap())
                / (n - F::from_f64(3.).unwrap())
                * ((n.powf(F::from_f64(2.).unwrap()) - F::from_f64(1.).unwrap()) * kurtosis
                    - F::from_f64(3.).unwrap()
                        * (n - F::from_f64(1.).unwrap()).powf(F::from_f64(2.).unwrap()));
        }
        kurtosis - F::from_f64(3.).unwrap()
    }
}

impl<F: Float + FromPrimitive + AddAssign + SubAssign> Revertable<F> for Kurtosis<F> {
    fn revert(&mut self, x: F) -> Result<(), &'static str> {
        self.central_moments.revert(x)
    }
}

impl<F: Float + FromPrimitive + AddAssign + SubAssign> RollableUnivariate<F> for Kurtosis<F> {}
