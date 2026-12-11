//! Two Sample Kolmogorov-Smirnov Test

use std::cmp::Ordering;

/// Two sample test result.
pub struct TestResult {
    pub is_rejected: bool,
    pub statistic: f64,
    pub reject_probability: f64,
    pub critical_value: f64,
    pub confidence: f64,
}

/// Perform a two sample Kolmogorov-Smirnov test on given samples.
///
/// The samples must have length > 7 elements for the test to be valid.
///
/// # Panics
///
/// There are assertion panics if either sequence has <= 7 elements.
///
/// # Examples
///
/// ```
/// extern crate kolmogorov_smirnov as ks;
///
/// let xs = vec!(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12);
/// let ys = vec!(12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0);
/// let confidence = 0.95;
///
/// let result = ks::test(&xs, &ys, confidence);
///
/// if result.is_rejected {
///     println!("{:?} and {:?} are not from the same distribution with probability {}.",
///       xs, ys, result.reject_probability);
/// }
/// ```
pub fn test<T: Ord + Clone>(xs: &[T], ys: &[T], confidence: f64) -> TestResult {
    assert!(xs.len() > 0 && ys.len() > 0);
    assert!(0.0 < confidence && confidence < 1.0);

    // Only supports samples of size > 7.
    assert!(xs.len() > 7 && ys.len() > 7);

    let statistic = calculate_statistic(xs, ys);
    let critical_value = calculate_critical_value(xs.len(), ys.len(), confidence);

    let reject_probability = calculate_reject_probability(statistic, xs.len(), ys.len());
    let is_rejected = reject_probability > confidence;

    TestResult {
        is_rejected: is_rejected,
        statistic: statistic,
        reject_probability: reject_probability,
        critical_value: critical_value,
        confidence: confidence,
    }
}

/// Wrapper type for f64 to implement Ord and make usable with test.
#[derive(Clone, Copy, Debug)]
struct OrderableF64 {
    val: f64,
}

impl OrderableF64 {
    fn new(val: f64) -> OrderableF64 {
        OrderableF64 { val: val }
    }
}

impl PartialEq for OrderableF64 {
    fn eq(&self, other: &Self) -> bool {
        self.cmp(other) == Ordering::Equal
    }
}

impl Eq for OrderableF64 {}

impl PartialOrd for OrderableF64 {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        Some(self.cmp(other))
    }
}

impl Ord for OrderableF64 {
    /// Total order over all f64 values, including NaN, so that sorting and
    /// merging never panic on incomparable elements. NaN values are ordered
    /// after every number and compare equal to one another.
    fn cmp(&self, other: &Self) -> Ordering {
        match self.val.partial_cmp(&other.val) {
            Some(ordering) => ordering,
            None => {
                if self.val.is_nan() {
                    if other.val.is_nan() {
                        Ordering::Equal
                    } else {
                        Ordering::Greater
                    }
                } else {
                    // self is a number, so the incomparable other value is NaN.
                    Ordering::Less
                }
            }
        }
    }
}

/// Perform a two sample Kolmogorov-Smirnov test on given f64 samples.
///
/// This is necessary because f64 does not implement Ord in Rust as some
/// elements are incomparable, e.g. NaN. This function wraps the f64s in an
/// implementation of Ord which extends the ordinary floating point ordering
/// into a total order: NaN values sort after all numbers and compare equal to
/// one another, so any finite or NaN input is accepted without panicking.
///
/// The samples must have length > 7 elements for the test to be valid.
///
/// # Panics
///
/// There are assertion panics if either sequence has <= 7 elements.
///
/// # Examples
///
/// ```
/// extern crate kolmogorov_smirnov as ks;
///
/// let xs = vec!(0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 12.0);
/// let ys = vec!(12.0, 11.0, 10.0, 9.0, 8.0, 7.0, 6.0, 5.0, 4.0, 3.0, 2.0, 1.0, 0.0);
/// let confidence = 0.95;
///
/// let result = ks::test_f64(&xs, &ys, confidence);
///
/// if result.is_rejected {
///     println!("{:?} and {:?} are not from the same distribution with probability {}.",
///       xs, ys, result.reject_probability);
/// }
/// ```
pub fn test_f64(xs: &[f64], ys: &[f64], confidence: f64) -> TestResult {
    let xs: Vec<OrderableF64> = xs.iter().map(|&f| OrderableF64::new(f)).collect();
    let ys: Vec<OrderableF64> = ys.iter().map(|&f| OrderableF64::new(f)).collect();

    test(&xs, &ys, confidence)
}

/// Calculate the test statistic for the two sample Kolmogorov-Smirnov test.
///
/// The test statistic is the maximum vertical distance between the ECDFs of
/// the two samples.
///
/// The two sorted samples are merged once, tie block by tie block. An ECDF
/// only changes value at the end of a block of equal observations, so the
/// distance is evaluated exactly once per distinct observed value, with both
/// cumulative counts taken at that value. Evaluating the distance partway
/// through a block of equal values (as a binary search per element would)
/// compares ECDF levels that neither distribution ever attains and produces
/// an inflated, incorrect statistic whenever a sample contains repeated
/// values.
fn calculate_statistic<T: Ord + Clone>(xs: &[T], ys: &[T]) -> f64 {
    let n = xs.len();
    let m = ys.len();

    assert!(n > 0 && m > 0);

    let mut sorted_xs = xs.to_vec();
    let mut sorted_ys = ys.to_vec();
    sorted_xs.sort_unstable();
    sorted_ys.sort_unstable();

    // Number of observations in each sample not greater than the current
    // distinct value of the merge.
    let mut i = 0usize;
    let mut j = 0usize;
    let mut statistic = 0.0f64;
    let n_f64 = n as f64;
    let m_f64 = m as f64;

    while i < n || j < m {
        if j == m || (i < n && sorted_xs[i] < sorted_ys[j]) {
            // Value occurs only in xs: walk to the end of its tie block.
            let block_start = i;
            i += 1;
            while i < n && sorted_xs[i] == sorted_xs[block_start] {
                i += 1;
            }
        } else if i == n || sorted_ys[j] < sorted_xs[i] {
            // Value occurs only in ys: walk to the end of its tie block.
            let block_start = j;
            j += 1;
            while j < m && sorted_ys[j] == sorted_ys[block_start] {
                j += 1;
            }
        } else {
            // Same value in both samples: advance through both tie blocks.
            let block_start_x = i;
            i += 1;
            while i < n && sorted_xs[i] == sorted_xs[block_start_x] {
                i += 1;
            }
            let block_start_y = j;
            j += 1;
            while j < m && sorted_ys[j] == sorted_ys[block_start_y] {
                j += 1;
            }
        }

        let diff = (i as f64 / n_f64 - j as f64 / m_f64).abs();
        if diff > statistic {
            statistic = diff;
        }
    }

    statistic
}

/// Calculate the probability that the null hypothesis is false for a two sample
/// Kolmogorov-Smirnov test. Can only reject the null hypothesis if this
/// evidence exceeds the confidence level required.
fn calculate_reject_probability(statistic: f64, n1: usize, n2: usize) -> f64 {
    // Only supports samples of size > 7.
    assert!(n1 > 7 && n2 > 7);

    let n1 = n1 as f64;
    let n2 = n2 as f64;

    let factor = ((n1 * n2) / (n1 + n2)).sqrt();
    let term = (factor + 0.12 + 0.11 / factor) * statistic;

    let reject_probability = kolmogorov_cdf(term);

    reject_probability.max(0.0).min(1.0)
}

/// Calculate the critical value for the two sample Kolmogorov-Smirnov test.
///
/// The test statistic is bounded by one, so the critical value is located by
/// bisection on [0, 1]. The search runs to floating point resolution and
/// returns the best attainable estimate rather than panicking.
///
/// # Examples
///
/// ```
/// extern crate kolmogorov_smirnov as ks;
///
/// let critical_value = ks::calculate_critical_value(256, 256, 0.95);
/// println!("Critical value at 95% confidence for samples of size 256 is {}",
///       critical_value);
/// ```
pub fn calculate_critical_value(n1: usize, n2: usize, confidence: f64) -> f64 {
    assert!(0.0 < confidence && confidence < 1.0);

    // Only supports samples of size > 7.
    assert!(n1 > 7 && n2 > 7);

    // The test statistic is between zero and one so can binary search quickly
    // for the critical value.
    let mut low = 0.0;
    let mut high = 1.0;

    for _ in 0..200 {
        let mid = low + (high - low) / 2.0;

        if mid == low || mid == high {
            // The interval is at floating point resolution; further bisection
            // cannot change the value.
            return mid;
        }

        let reject_probability = calculate_reject_probability(mid, n1, n2);

        if reject_probability > confidence {
            // Maintain invariant that reject_probability(high) > confidence.
            high = mid;
        } else {
            // Maintain invariant that reject_probability(low) <= confidence.
            low = mid;
        }
    }

    high
}

const PI: f64 = 3.14159265358979323846264338327950288_f64;

/// Cumulative distribution function F_K(lambda) of the Kolmogorov
/// distribution, i.e. P(K <= lambda) for the limiting random variable of the
/// KS statistic.
///
/// Two equivalent series are used, each convergent on its half of the domain:
/// the theta-function series for small lambda, where the alternating
/// exponential series used previously fails to converge within any fixed
/// iteration budget, and the alternating series for large lambda. Every finite
/// non-negative input converges and the result is clamped to [0, 1], so this
/// function cannot panic.
fn kolmogorov_cdf(lambda: f64) -> f64 {
    if lambda <= 0.0 {
        return 0.0;
    }

    if lambda <= 0.755 {
        // F(lambda) = sqrt(2*pi)/lambda *
        //             sum_{k=1..inf} exp(-(2k-1)^2 * pi^2 / (8 lambda^2))
        let coefficient = (2.0 * PI).sqrt() / lambda;
        if !coefficient.is_finite() {
            // Every term underflows to zero at such a tiny lambda.
            return 0.0;
        }
        let mut sum = 0.0;
        let mut k: u32 = 1;

        loop {
            let odd = (2 * k - 1) as f64;
            let term = (-(odd * odd) * PI * PI / (8.0 * lambda * lambda)).exp();
            sum += term;

            if term <= 1e-17 || k >= 10_000 {
                break;
            }
            k += 1;
        }

        return (coefficient * sum).min(1.0);
    }

    // F(lambda) = 1 - 2 * sum_{j=1..inf} (-1)^(j-1) exp(-2 j^2 lambda^2)
    let mut sum = 0.0;
    let mut j: u32 = 1;

    loop {
        let j_f64 = j as f64;
        let term = 2.0 * (-2.0 * j_f64 * j_f64 * lambda * lambda).exp();

        if j % 2 == 1 {
            sum += term;
        } else {
            sum -= term;
        }

        if term < 1e-17 || j >= 10_000 {
            break;
        }
        j += 1;
    }

    (1.0 - sum).max(0.0).min(1.0)
}

#[cfg(test)]
mod tests {
    extern crate quickcheck;
    extern crate rand;

    use self::quickcheck::{Arbitrary, Gen, QuickCheck, Testable, TestResult, StdGen};
    use self::rand::Rng;
    use self::rand::distributions::{Normal, IndependentSample};
    use std::cmp;
    use std::usize;

    use super::{test, test_f64, calculate_critical_value,
                calculate_reject_probability, kolmogorov_cdf, calculate_statistic};
    use ecdf::Ecdf;

    const EPSILON: f64 = 1e-10;

    fn check<A: Testable>(f: A) {
        // Need - 1 to ensure space for creating non-overlapping samples.
        let g = StdGen::new(rand::thread_rng(), usize::MAX - 1);
        QuickCheck::new().gen(g).quickcheck(f);
    }

    /// Wrapper for generating sample data with QuickCheck.
    ///
    /// Samples must be sequences of u64 values with more than 7 elements.
    #[derive(Debug, Clone)]
    struct Samples {
        vec: Vec<u64>,
    }

    impl Samples {
        fn min(&self) -> u64 {
            let &min = self.vec.iter().min().unwrap();
            min
        }

        fn max(&self) -> u64 {
            let &max = self.vec.iter().max().unwrap();
            max
        }

        fn shuffle(&mut self) {
            let mut rng = rand::thread_rng();
            rng.shuffle(&mut self.vec);
        }
    }

    impl Arbitrary for Samples {
        fn arbitrary<G: Gen>(g: &mut G) -> Samples {
            // Limit size of generated sample set to 1024
            let max = cmp::min(g.size(), 1024);

            let size = g.gen_range(8, max);
            let vec = (0..size).map(|_| u64::arbitrary(g)).collect();

            Samples { vec: vec }
        }

        fn shrink(&self) -> Box<Iterator<Item = Samples>> {
            let vec: Vec<u64> = self.vec.clone();
            let shrunk: Box<Iterator<Item = Vec<u64>>> = vec.shrink();

            Box::new(shrunk.filter(|v| v.len() > 7).map(|v| Samples { vec: v }))
        }
    }

    #[test]
    #[should_panic(expected="assertion failed: xs.len() > 0 && ys.len() > 0")]
    fn test_panics_on_empty_samples_set() {
        let xs: Vec<u64> = vec![];
        let ys: Vec<u64> = vec![0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12];
        test(&xs, &ys, 0.95);
    }

    #[test]
    #[should_panic(expected="assertion failed: xs.len() > 0 && ys.len() > 0")]
    fn test_panics_on_empty_other_samples_set() {
        let xs: Vec<u64> = vec![0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12];
        let ys: Vec<u64> = vec![];
        test(&xs, &ys, 0.95);
    }

    #[test]
    #[should_panic(expected="assertion failed: 0.0 < confidence && confidence < 1.0")]
    fn test_panics_on_confidence_leq_zero() {
        let xs: Vec<u64> = vec![0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12];
        let ys: Vec<u64> = vec![0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12];
        test(&xs, &ys, 0.0);
    }

    #[test]
    #[should_panic(expected="assertion failed: 0.0 < confidence && confidence < 1.0")]
    fn test_panics_on_confidence_geq_one() {
        let xs: Vec<u64> = vec![0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12];
        let ys: Vec<u64> = vec![0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12];
        test(&xs, &ys, 1.0);
    }

    /// Alternative calculation for the test statistic for the two sample
    /// Kolmogorov-Smirnov test. This simple implementation is used as a
    /// verification check against actual calculation used.
    fn calculate_statistic_alt<T: Ord + Clone>(xs: &[T], ys: &[T]) -> f64 {
        assert!(xs.len() > 0 && ys.len() > 0);

        let ecdf_xs = Ecdf::new(xs);
        let ecdf_ys = Ecdf::new(ys);

        let mut statistic = 0.0;

        for x in xs.iter() {
            let diff = (ecdf_xs.value(x.clone()) - ecdf_ys.value(x.clone())).abs();
            if diff > statistic {
                statistic = diff;
            }
        }

        for y in ys.iter() {
            let diff = (ecdf_xs.value(y.clone()) - ecdf_ys.value(y.clone())).abs();
            if diff > statistic {
                statistic = diff;
            }
        }

        statistic
    }

    #[test]
    fn test_calculate_statistic() {
        fn prop(xs: Samples, ys: Samples) -> bool {
            let result = test(&xs.vec, &ys.vec, 0.95);
            let actual = result.statistic;
            let expected = calculate_statistic_alt(&xs.vec, &ys.vec);

            actual == expected
        }

        check(prop as fn(Samples, Samples) -> bool);
    }

    #[test]
    fn test_statistic_is_between_zero_and_one() {
        fn prop(xs: Samples, ys: Samples) -> bool {
            let result = test(&xs.vec, &ys.vec, 0.95);
            let actual = result.statistic;

            0.0 <= actual && actual <= 1.0
        }

        check(prop as fn(Samples, Samples) -> bool);
    }

    #[test]
    fn test_statistic_is_zero_for_identical_samples() {
        fn prop(xs: Samples) -> bool {
            let ys = xs.clone();

            let result = test(&xs.vec, &ys.vec, 0.95);

            result.statistic == 0.0
        }

        check(prop as fn(Samples) -> bool);
    }

    #[test]
    fn test_statistic_is_zero_for_permuted_sample() {
        fn prop(xs: Samples) -> bool {
            let mut ys = xs.clone();
            ys.shuffle();

            let result = test(&xs.vec, &ys.vec, 0.95);

            result.statistic == 0.0
        }

        check(prop as fn(Samples) -> bool);
    }

    #[test]
    fn test_statistic_is_one_for_samples_with_no_overlap_in_support() {
        fn prop(xs: Samples) -> bool {
            let mut ys = xs.clone();

            // Shift ys so that ys.min > xs.max.
            let ys_min = xs.max() + 1;
            ys.vec = ys.vec.iter().map(|&y| cmp::max(y, ys_min)).collect();

            let result = test(&xs.vec, &ys.vec, 0.95);

            result.statistic == 1.0
        }

        check(prop as fn(Samples) -> bool);
    }

    #[test]
    fn test_statistic_is_one_half_for_sample_with_non_overlapping_in_support_replicate_added() {
        fn prop(xs: Samples) -> bool {
            let mut ys = xs.clone();

            // Shift ys so that ys.min > xs.max.
            let ys_min = xs.max() + 1;
            ys.vec = ys.vec.iter().map(|&y| cmp::max(y, ys_min)).collect();

            // Add all the original items back too.
            for &x in xs.vec.iter() {
                ys.vec.push(x);
            }

            let result = test(&xs.vec, &ys.vec, 0.95);

            result.statistic == 0.5
        }

        check(prop as fn(Samples) -> bool);
    }

    #[test]
    fn test_statistic_is_one_div_length_for_sample_with_additional_low_value() {
        fn prop(xs: Samples) -> bool {
            // Add a extra sample of early weight to ys.
            let min = xs.min();
            let mut ys = xs.clone();
            ys.vec.push(min - 1);

            let result = test(&xs.vec, &ys.vec, 0.95);
            let expected = 1.0 / ys.vec.len() as f64;

            result.statistic == expected
        }

        check(prop as fn(Samples) -> bool);
    }

    #[test]
    fn test_statistic_is_one_div_length_for_sample_with_additional_high_value() {
        fn prop(xs: Samples) -> bool {
            // Add a extra sample of late weight to ys.
            let max = xs.max();
            let mut ys = xs.clone();
            ys.vec.push(max + 1);

            let result = test(&xs.vec, &ys.vec, 0.95);
            let expected = 1.0 / ys.vec.len() as f64;

            (result.statistic - expected).abs() < EPSILON
        }

        check(prop as fn(Samples) -> bool);
    }

    #[test]
    fn test_statistic_is_one_div_length_for_sample_with_additional_low_and_high_values() {
        fn prop(xs: Samples) -> bool {
            // Add a extra sample of late weight to ys.
            let min = xs.min();
            let max = xs.max();

            let mut ys = xs.clone();

            ys.vec.push(min - 1);
            ys.vec.push(max + 1);

            let result = test(&xs.vec, &ys.vec, 0.95);
            let expected = 1.0 / ys.vec.len() as f64;

            (result.statistic - expected).abs() < EPSILON
        }

        check(prop as fn(Samples) -> bool);
    }

    #[test]
    fn test_statistic_is_n_div_length_for_sample_with_additional_n_low_values() {
        fn prop(xs: Samples, n: u8) -> bool {
            // Add extra sample of early weight to ys.
            let min = xs.min();
            let mut ys = xs.clone();
            for j in 0..n {
                ys.vec.push(min - (j as u64) - 1);
            }

            let result = test(&xs.vec, &ys.vec, 0.95);
            let expected = n as f64 / ys.vec.len() as f64;

            result.statistic == expected
        }

        check(prop as fn(Samples, u8) -> bool);
    }

    #[test]
    fn test_statistic_is_n_div_length_for_sample_with_additional_n_high_values() {
        fn prop(xs: Samples, n: u8) -> bool {
            // Add extra sample of early weight to ys.
            let max = xs.max();
            let mut ys = xs.clone();
            for j in 0..n {
                ys.vec.push(max + (j as u64) + 1);
            }

            let result = test(&xs.vec, &ys.vec, 0.95);
            let expected = n as f64 / ys.vec.len() as f64;

            (result.statistic - expected).abs() < EPSILON
        }

        check(prop as fn(Samples, u8) -> bool);
    }

    #[test]
    fn test_statistic_is_n_div_length_for_sample_with_additional_n_low_and_high_values() {
        fn prop(xs: Samples, n: u8) -> bool {
            // Add extra sample of early weight to ys.
            let min = xs.min();
            let max = xs.max();
            let mut ys = xs.clone();
            for j in 0..n {
                ys.vec.push(min - (j as u64) - 1);
                ys.vec.push(max + (j as u64) + 1);
            }

            let result = test(&xs.vec, &ys.vec, 0.95);
            let expected = n as f64 / ys.vec.len() as f64;

            (result.statistic - expected).abs() < EPSILON
        }

        check(prop as fn(Samples, u8) -> bool);
    }

    #[test]
    fn test_statistic_is_n_or_m_div_length_for_sample_with_additional_n_low_and_m_high_values() {
        fn prop(xs: Samples, n: u8, m: u8) -> bool {
            // Add extra sample of early weight to ys.
            let min = xs.min();
            let max = xs.max();
            let mut ys = xs.clone();
            for j in 0..n {
                ys.vec.push(min - (j as u64) - 1);
            }

            for j in 0..m {
                ys.vec.push(max + (j as u64) + 1);
            }

            let result = test(&xs.vec, &ys.vec, 0.95);
            let expected = cmp::max(n, m) as f64 / ys.vec.len() as f64;

            (result.statistic - expected).abs() < EPSILON
        }

        check(prop as fn(Samples, u8, u8) -> bool);
    }

    #[test]
    fn test_is_rejected_if_reject_probability_greater_than_confidence() {
        fn prop(xs: Samples, ys: Samples) -> bool {
            let result = test(&xs.vec, &ys.vec, 0.95);

            if result.is_rejected {
                result.reject_probability > 0.95
            } else {
                result.reject_probability <= 0.95
            }
        }

        check(prop as fn(Samples, Samples) -> bool);
    }

    #[test]
    fn test_reject_probability_is_zero_for_identical_samples() {
        fn prop(xs: Samples) -> bool {
            let ys = xs.clone();

            let result = test(&xs.vec, &ys.vec, 0.95);

            result.reject_probability == 0.0
        }

        check(prop as fn(Samples) -> bool);
    }

    #[test]
    fn test_reject_probability_is_zero_for_permuted_sample() {
        fn prop(xs: Samples) -> bool {
            let mut ys = xs.clone();
            ys.shuffle();

            let result = test(&xs.vec, &ys.vec, 0.95);

            result.reject_probability == 0.0
        }

        check(prop as fn(Samples) -> bool);
    }

    // ----------------------------------------------------------------------
    // Regression tests for the tie handling defect: the statistic must be the
    // exact maximum ECDF gap, which an implementation evaluating partial tie
    // block weights overestimates whenever values repeat.
    // ----------------------------------------------------------------------

    #[test]
    fn test_statistic_tie_minimal_counterexample() {
        // [0] vs [0, 0]: the ECDFs coincide at every observed value.
        let xs = vec![0u64];
        let ys = vec![0u64, 0u64];
        assert_eq!(calculate_statistic(&xs, &ys), 0.0);
    }

    #[test]
    fn test_statistic_with_heavy_ties_matches_exact_counts() {
        // Hand-computed via the sorted merge of cumulative counts.
        let xs = vec![0u64, 0, 1, 1, 1, 2, 2];
        let ys = vec![0u64, 1, 1, 2, 2, 2, 2, 2];
        let expected = calculate_statistic_alt(&xs, &ys);
        assert_eq!(calculate_statistic(&xs, &ys), expected);
        // Exact rational: the widest gap is at value 1: 5/7 - 3/8.
        let hand = (5.0f64 / 7.0 - 3.0 / 8.0).abs();
        assert_eq!(expected, hand);
    }

    #[test]
    fn test_statistic_is_invariant_under_shuffling() {
        fn prop(xs: Samples, ys: Samples) -> TestResult {
            let mut shuffled_x = xs.clone();
            let mut shuffled_y = ys.clone();
            shuffled_x.shuffle();
            shuffled_y.shuffle();

            let a = test(&xs.vec, &ys.vec, 0.95);
            let b = test(&shuffled_x.vec, &shuffled_y.vec, 0.95);

            TestResult::from_bool(a.statistic == b.statistic &&
                                  a.reject_probability == b.reject_probability &&
                                  a.critical_value == b.critical_value &&
                                  a.is_rejected == b.is_rejected)
        }

        check(prop as fn(Samples, Samples) -> TestResult);
    }

    #[test]
    fn test_result_is_identical_when_samples_are_swapped() {
        fn prop(xs: Samples, ys: Samples) -> TestResult {
            let a = test(&xs.vec, &ys.vec, 0.95);
            let b = test(&ys.vec, &xs.vec, 0.95);

            TestResult::from_bool(a.statistic == b.statistic &&
                                  a.reject_probability == b.reject_probability &&
                                  a.critical_value == b.critical_value &&
                                  a.is_rejected == b.is_rejected)
        }

        check(prop as fn(Samples, Samples) -> TestResult);
    }

    #[test]
    fn test_bundled_latency_samples_match_exact_statistic() {
        // The original defect reported 0.038... instead of 0.0034825.
        let day1: Vec<i64> = include_str!("../dat/latency_ms.day1.tsv")
            .split_whitespace()
            .map(|s| s.parse().unwrap())
            .collect();
        let day2: Vec<i64> = include_str!("../dat/latency_ms.day2.tsv")
            .split_whitespace()
            .map(|s| s.parse().unwrap())
            .collect();

        let result = test(&day1, &day2, 0.95);
        let expected = calculate_statistic_alt(&day1, &day2);

        assert_eq!(result.statistic, expected);
        assert!((result.statistic - 0.0034825).abs() < 1e-12);
        assert!(!result.is_rejected);
    }

    #[test]
    fn test_backfilled_sample_matches_exact_statistic() {
        let day1: Vec<i64> = include_str!("../dat/latency_ms.day1.tsv")
            .split_whitespace()
            .map(|s| s.parse().unwrap())
            .collect();
        let backfill: Vec<i64> = include_str!("../dat/latency_ms.day1_backfill.tsv")
            .split_whitespace()
            .map(|s| s.parse().unwrap())
            .collect();

        let result = test(&day1, &backfill, 0.95);
        let expected = calculate_statistic_alt(&day1, &backfill);

        assert_eq!(result.statistic, expected);
        assert!(!result.is_rejected);
    }

    // ----------------------------------------------------------------------
    // kolmogorov_cdf: no panics over the whole domain and agreement with an
    // independent high precision reference on a grid of values.
    // ----------------------------------------------------------------------

    #[test]
    fn kolmogorov_cdf_never_panics_and_stays_in_unit_interval() {
        let mut lambda = 1e-300_f64;
        for _ in 0..2000 {
            let value = kolmogorov_cdf(lambda);
            assert!(value >= 0.0 && value <= 1.0);
            lambda *= 1.4;
        }
        // Extremal inputs must be handled gracefully as well.
        assert_eq!(kolmogorov_cdf(0.0), 0.0);
        assert!(kolmogorov_cdf(f64::MAX) <= 1.0);
        assert!(kolmogorov_cdf(f64::MIN) == 0.0);
    }

    #[test]
    fn kolmogorov_cdf_matches_independent_reference_values() {
        // Constants produced by an independent Python implementation using the
        // same two convergent series, evaluated with IEEE double precision.
        const REFERENCE: &[(f64, f64)] = &[
            (1e-12, 0.0),
            (1e-4, 0.0),
            (0.0024899976293009597, 0.0),
            (0.1, 6.6093052422456986e-53),
            (0.5, 0.036054756335124914),
            (0.755, 0.38124391501477845),
            (0.756, 0.38292440552392293),
            (1.0, 0.7300003283226455),
            (1.3581015292863658, 0.95000078492906204),
            (2.0, 0.99932907474422028),
            (10.0, 1.0),
        ];

        for &(lambda, expected) in REFERENCE {
            let actual = kolmogorov_cdf(lambda);
            assert!((actual - expected).abs() < 1e-12,
                    "lambda={}: got {}, expected {}", lambda, actual, expected);
        }
    }

    #[test]
    fn reject_probability_matches_independent_reference_values() {
        // (statistic, n1, n2, expected reject probability)
        const REFERENCE: &[(f64, usize, usize, f64)] = &[
            (0.0, 50000, 48000, 0.0),
            (0.0034825, 50000, 48000, 0.072642704309780787),
            (0.0399169921875, 8192, 256, 0.18365715210653838),
            (0.361572265625, 8192, 256, 1.0),
            (1.0, 8, 8, 0.99984438146276899),
        ];

        for &(statistic, n1, n2, expected) in REFERENCE {
            let actual = calculate_reject_probability(statistic, n1, n2);
            assert!((actual - expected).abs() < 1e-12,
                    "d={}, n1={}, n2={}: got {}, expected {}",
                    statistic, n1, n2, actual, expected);
        }
    }

    #[test]
    fn critical_value_matches_independent_reference_values() {
        // (n1, n2, confidence, expected critical value)
        const REFERENCE: &[(usize, usize, f64, f64)] = &[
            (8, 8, 0.95, 0.62441316750462095),
            (16, 256, 0.95, 0.33708782231979972),
            (256, 16, 0.95, 0.33708782231979972),
            (256, 256, 0.95, 0.11867932034914244),
            (1000, 1000, 0.99, 0.072385156495208131),
            (50000, 48000, 0.95, 0.0086716928626669187),
            (50000, 50003, 0.95, 0.0085826896726081021),
            (300, 500, 0.90, 0.088549255702880969),
        ];

        for &(n1, n2, confidence, expected) in REFERENCE {
            let actual = calculate_critical_value(n1, n2, confidence);
            assert!((actual - expected).abs() < 1e-12,
                    "n1={}, n2={}, conf={}: got {}, expected {}",
                    n1, n2, confidence, actual, expected);
        }
    }

    #[test]
    fn critical_value_never_panics_for_valid_inputs() {
        // Exercise many sizes and confidence levels, including extremes close
        // to the boundaries of the valid domain.
        for &confidence in &[0.01, 0.5, 0.95, 0.99, 0.999999] {
            for &n in &[8usize, 9, 16, 255, 256, 1024, 100_000] {
                let value = calculate_critical_value(n, n, confidence);
                assert!(value >= 0.0 && value <= 1.0);
            }
        }

        // A confidence level that no attainable statistic can reach at the
        // minimum supported sizes must resolve to the upper bound 1.0 instead
        // of running past the iteration budget and panicking.
        let unreachable = calculate_critical_value(8, 8, 0.9999);
        assert!(unreachable >= 0.0 && unreachable <= 1.0);

        let near_one = calculate_critical_value(100_000, 100_000, 1.0 - f64::EPSILON);
        assert!(near_one >= 0.0 && near_one <= 1.0);
    }

    // ----------------------------------------------------------------------
    // Floating point inputs, including NaN, must never panic and must give the
    // same result regardless of input ordering or which side is which.
    // ----------------------------------------------------------------------

    #[test]
    fn test_f64_handles_nan_without_panicking() {
        let xs: Vec<f64> = vec![1.0, 1.0, 2.0, 2.0, 3.0, 3.0, 4.0, 4.0];
        let ys: Vec<f64> = vec![f64::NAN, 1.0, 2.0, f64::NAN, 3.0, 4.0, 5.0, 6.0];

        let result = test_f64(&xs, &ys, 0.95);
        assert!(result.statistic >= 0.0 && result.statistic <= 1.0);
    }

    #[test]
    fn test_f64_result_invariant_under_shuffle_and_swap() {
        let xs: Vec<f64> = include_str!("../dat/normal_0_1.tsv")
            .split_whitespace()
            .take(512)
            .map(|s| s.parse().unwrap())
            .collect();
        let ys: Vec<f64> = include_str!("../dat/normal_0_1.1.tsv")
            .split_whitespace()
            .take(512)
            .map(|s| s.parse().unwrap())
            .collect();

        let mut shuffled_x = xs.clone();
        let mut shuffled_y = ys.clone();
        rand::thread_rng().shuffle(&mut shuffled_x);
        rand::thread_rng().shuffle(&mut shuffled_y);

        let a = test_f64(&xs, &ys, 0.95);
        let b = test_f64(&shuffled_x, &shuffled_y, 0.95);
        let c = test_f64(&ys, &xs, 0.95);

        assert_eq!(a.statistic, b.statistic);
        assert_eq!(a.reject_probability, b.reject_probability);
        assert_eq!(a.critical_value, b.critical_value);
        assert_eq!(a.is_rejected, b.is_rejected);

        assert_eq!(a.statistic, c.statistic);
        assert_eq!(a.reject_probability, c.reject_probability);
        assert_eq!(a.critical_value, c.critical_value);
        assert_eq!(a.is_rejected, c.is_rejected);
    }

    #[test]
    fn test_f64_near_identical_large_samples_do_not_panic() {
        // Regression for the "No convergence" panic: 200k float samples where
        // one side only adds a handful of extra observations.
        let mut rng = rand::thread_rng();
        let xs: Vec<f64> = (0..200_000)
            .map(|_| Normal::new(10.0, 2.0).ind_sample(&mut rng))
            .collect();
        let mut ys = xs.clone();
        for _ in 0..7 {
            ys.push(Normal::new(10.0, 2.0).ind_sample(&mut rng));
        }

        let result = test_f64(&xs, &ys, 0.95);
        assert!(result.reject_probability >= 0.0 &&
                result.reject_probability <= 1.0);
    }
}
