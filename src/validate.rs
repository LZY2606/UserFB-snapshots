use ndarray::ArrayView1;

use crate::{CsapsError::InvalidInputData, Real, Result};

pub(crate) fn validate_data_sites<T>(x: ArrayView1<T>) -> Result<()>
where
    T: Real<T>,
{
    // Compare the values themselves: relative "almost equal" comparisons reject
    // perfectly valid data sites whose absolute spacing is small compared to
    // their offset (Unix timestamps, absolute depths, ...).  `partial_cmp`
    // also rejects NaN.
    for w in x.windows(2) {
        let e1 = w[0];
        let e2 = w[1];
        if e2.partial_cmp(&e1) != Some(std::cmp::Ordering::Greater) {
            return Err(InvalidInputData(
                "Data site values must satisfy the condition: x1 < x2 < ... < xN".to_string(),
            ));
        }
    }

    Ok(())
}

pub(crate) fn validate_smooth_value<T>(smooth: T) -> Result<()>
where
    T: Real<T>,
{
    if smooth < T::zero() || smooth > T::one() {
        return Err(InvalidInputData(format!(
            "`smooth` value must be in range 0..1, given {:?}",
            smooth
        )));
    }

    Ok(())
}
