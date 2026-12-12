use num::{Float, FromPrimitive};
use std::ops::{AddAssign, SubAssign};

use crate::count::Count;
use crate::stats::{Revertable, Univariate};
use serde::{Deserialize, Serialize};
/// Computes central moments using Welford's algorithm.
///
/// Both insertion (`update`) and removal (`revert`) are supported. The recurrence relations
/// follow Pebay (2008), extended to the down-weighting (removal) case.
///
/// Missing observations (`NaN`) are not folded into the arithmetic: they only increment
/// `missing`, so a single `NaN` can never poison the accumulators. As long as `missing > 0`
/// the consumer statistics report `NaN`; once every missing observation has left the window
/// or been reverted, finite outputs are available again.
/// # References
/// [^1]: [Pebay, P., 2008. Formulas for robust, one-pass parallel computation of covariances and arbitrary-order statistical moments. Sandia Report SAND2008-6212.](https://www.osti.gov/biblio/1028931)
///
/// [^2]: [Wikipedia article on algorithms for calculating variance](https://www.wikiwand.com/en/Algorithms_for_calculating_variance#/Covariance)
#[derive(Clone, Copy, Debug, Serialize, Deserialize)]
pub struct CentralMoments<F: Float + FromPrimitive + AddAssign + SubAssign> {
    /// Last insertion/removal step size, i.e. the change of the mean on the last update.
    pub delta: F,
    /// Mean of the observed finite values. The historical name is kept for compatibility.
    pub sum_delta: F,
    /// Sum of squared differences from the mean, order 2.
    pub m2: F,
    /// Sum of cubed differences from the mean, order 3.
    pub m3: F,
    /// Sum of fourth-power differences from the mean, order 4.
    pub m4: F,
    /// Number of finite observations folded into the moments.
    pub count: Count<F>,
    /// Number of missing (`NaN`) observations currently seen.
    #[serde(default)]
    pub missing: u64,
    /// Sum of squares of the finite observations, kept as a robust data scale.
    #[serde(default = "default_zero")]
    pub sum_sq: F,
    /// Total number of insertion/removal steps performed, used to scale the noise guard.
    #[serde(default)]
    pub ops: u64,
}

fn default_zero<F: Float + FromPrimitive>() -> F {
    F::from_f64(0.).unwrap()
}
impl<F: Float + FromPrimitive + AddAssign + SubAssign> Default for CentralMoments<F> {
    fn default() -> Self {
        Self {
            delta: F::from_f64(0.).unwrap(),
            sum_delta: F::from_f64(0.).unwrap(),
            m2: F::from_f64(0.).unwrap(),
            m3: F::from_f64(0.).unwrap(),
            m4: F::from_f64(0.).unwrap(),
            count: Count::new(),
            missing: 0,
            sum_sq: F::from_f64(0.).unwrap(),
            ops: 0,
        }
    }
}
impl<F: Float + FromPrimitive + AddAssign + SubAssign> CentralMoments<F> {
    pub fn new() -> Self {
        Self::default()
    }

    /// Whether a missing observation is currently part of the data.
    pub fn has_missing(&self) -> bool {
        self.missing > 0
    }

    /// Inserts one observation. `NaN` values only bump the missing counter.
    pub fn update(&mut self, x: F) {
        if !x.is_nan() {
            let n = self.count.get();
            let big = F::from_f64(1.).unwrap();
            let three = F::from_f64(3.).unwrap();
            let four = F::from_f64(4.).unwrap();
            let six = F::from_f64(6.).unwrap();

            let n_new = n + big;
            let d = x - self.sum_delta;
            let a = d / n_new;
            let a2 = a * a;
            // Higher orders first, each using the still-unupdated lower moments.
            self.m4 = self.m4
                + d * a2 * a * n * (n * n - n + big)
                + six * a2 * self.m2
                - four * a * self.m3;
            self.m3 = self.m3 + d * a2 * n * (n - big) - three * a * self.m2;
            self.m2 += d * a * n;
            self.sum_delta += a;
            self.delta = a;
            self.sum_sq += x * x;
            self.count.update(x);
        }
        self.missing = self.missing.wrapping_add(if x.is_nan() { 1 } else { 0 });
        self.ops = self.ops.wrapping_add(1);
    }

    /// Removes one observation previously inserted with `update`. `NaN` values only release
    /// the missing counter. Returns an error when no observation is left to remove.
    pub fn revert(&mut self, x: F) -> Result<(), &'static str> {
        if (self.count.get() + F::from_u64(self.missing).unwrap())
            == F::from_f64(0.).unwrap()
        {
            return Err("Count cannot go below 0");
        }
        self.ops = self.ops.wrapping_add(1);
        if x.is_nan() {
            if self.missing == 0 {
                return Err("No missing observation to revert");
            }
            self.missing -= 1;
            return Ok(());
        }

        self.count.revert(x)?;
        let n = self.count.get();
        if n == F::from_f64(0.).unwrap() {
            // No finite observations remain, but missing ones may still be tracked.
            let missing = self.missing;
            self.clear();
            self.missing = missing;
            return Ok(());
        }

        let big = F::from_f64(1.).unwrap();
        let three = F::from_f64(3.).unwrap();
        let four = F::from_f64(4.).unwrap();
        let six = F::from_f64(6.).unwrap();

        let n_old = n + big;
        let d = x - self.sum_delta;
        let a = d / n;
        let a2 = a * a;
        // Down-weighting recurrences, expressed against the remaining n observations.
        let m2_new = self.m2 - d * a * n_old;
        let m3_new = self.m3 - d * a2 * n_old * (n - big) + three * a * m2_new;
        self.m4 = self.m4
            - d * a2 * a * n_old * (n * n - n + big)
            - six * a2 * m2_new
            + four * a * m3_new;
        self.m3 = m3_new;
        self.m2 = m2_new;
        self.sum_delta -= a;
        self.delta = a;
        self.sum_sq -= x * x;
        Ok(())
    }

    /// True when the accumulated variance is at the level of floating-point noise, i.e. the
    /// remaining observations are effectively identical.
    ///
    /// A non-positive `m2` can only result from rounding and is always treated as degenerate,
    /// since the shape statistics cannot be formed from it anyway. Otherwise the check only
    /// applies to a handful of survivors after a long cancellation chain (`n <= 32` and
    /// `ops >= 16n`): during a fresh fill (`ops ~= n`) raw Welford updates are exact, and in a
    /// full rolling window rounding errors average out, so the moments are trusted there. In
    /// the undo regime the residual noise is bounded by `eps * ops * sum of squares`. The
    /// exact one/two/three-point identities are handled by the statistics themselves.
    pub fn variance_is_negligible(&self) -> bool {
        let zero = F::from_f64(0.).unwrap();
        // Exact zero variance (e.g. a constant stream) or a non-positive `m2` produced by
        // rounding: the shape statistics cannot be formed either way.
        if self.m2 == zero || !self.m2.is_sign_positive() {
            return true;
        }
        let n = self.count.get();
        let steps = F::from_u64(self.ops).unwrap();
        if n > F::from_f64(32.).unwrap() || steps < n * F::from_f64(16.).unwrap() {
            return false;
        }
        let eps = F::epsilon();
        let scale = self.sum_sq.abs();
        let tolerance = eps * scale * steps * F::from_f64(64.).unwrap();
        self.m2.abs() <= tolerance
    }

    /// Resets every accumulator to the empty state.
    pub fn clear(&mut self) {
        *self = Self::default();
    }
}
