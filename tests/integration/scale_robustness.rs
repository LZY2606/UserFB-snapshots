//! Regression tests for scale robustness and shard merging.
//!
//! The vendored moment estimators used to walk a power-of-two unit in a loop
//! whose cost grew with the magnitude of the observations (hundreds of
//! iterations per point at `1e-120`), and its rescaling could turn the zero
//! initial sums into `NaN` via `0 * infinity`. The kurtosis merge also mixed
//! unscaled sums of the other shard into the aligned cross-terms, producing
//! wildly wrong kurtosis when shard scales differed.

use average::{Kurtosis, Merge};

struct Lcg(u64);

impl Lcg {
    fn uniform(&mut self) -> f64 {
        self.0 = self
            .0
            .wrapping_mul(6364136223846793005)
            .wrapping_add(1442695040888963407);
        ((self.0 >> 11) as f64 + 0.5) / (1u64 << 53) as f64
    }

    fn lognormal(&mut self, sigma: f64) -> f64 {
        let (u1, u2) = (self.uniform(), self.uniform());
        let z = (-2.0 * u1.ln()).sqrt() * (2.0 * std::f64::consts::PI * u2).cos();
        (sigma * z).exp()
    }

    fn next_u64(&mut self) -> u64 {
        self.0 = self
            .0
            .wrapping_mul(6364136223846793005)
            .wrapping_add(1442695040888963407);
        self.0
    }
}

fn rel_close(a: f64, b: f64, tol: f64) -> bool {
    let scale = a.abs().max(b.abs()).max(f64::MIN_POSITIVE);
    (a - b).abs() <= tol * scale
}

/// The same weights at very different overall levels must give identical
/// skewness/kurtosis (they are scale-invariant) and a mean/variance that
/// scale linearly/quadratically, without ever producing non-finite values.
#[test]
fn extreme_scale_invariance() {
    let mut rng = Lcg(2026);
    let base: Vec<f64> = (0..20_000).map(|_| rng.lognormal(1.5)).collect();

    let reference: Kurtosis = base.iter().copied().collect();
    assert!(reference.skewness().is_finite());
    assert!(reference.kurtosis().is_finite());
    let ref_skew = reference.skewness();
    let ref_kurt = reference.kurtosis();
    let ref_mean = reference.mean();
    let ref_var = reference.sample_variance();

    for level in [1e-30_f64, 1e-120, 1e-270, 1e270] {
        let scaled: Vec<f64> = base.iter().map(|&w| w * level).collect();
        let k: Kurtosis = scaled.iter().copied().collect();

        assert!(k.mean().is_finite(), "mean not finite at level {level:e}");
        assert!(k.skewness().is_finite(), "skew NaN at level {level:e}");
        assert!(k.kurtosis().is_finite(), "kurt NaN at level {level:e}");
        assert!(k.sample_skewness().is_finite());
        assert!(k.sample_excess_kurtosis().is_finite());

        assert!(
            rel_close(k.skewness(), ref_skew, 1e-12),
            "skew mismatch at {level:e}: {} vs {ref_skew}",
            k.skewness()
        );
        assert!(
            rel_close(k.kurtosis(), ref_kurt, 1e-12),
            "kurt mismatch at {level:e}: {} vs {ref_kurt}",
            k.kurtosis()
        );
        assert!(
            rel_close(k.sample_skewness(), reference.sample_skewness(), 1e-12),
            "sample skew mismatch at {level:e}"
        );
        assert!(
            rel_close(
                k.sample_excess_kurtosis(),
                reference.sample_excess_kurtosis(),
                1e-12
            ),
            "sample kurt mismatch at {level:e}"
        );
        assert!(
            rel_close(k.mean(), ref_mean * level, 1e-12),
            "mean scaling mismatch at {level:e}: {} vs {}",
            k.mean(),
            ref_mean * level
        );

        // Variance scales by level^2; only check when the result is f64-representable.
        let expected_var = ref_var * level * level;
        if expected_var.is_finite() && expected_var > f64::MIN_POSITIVE {
            assert!(
                rel_close(k.sample_variance(), expected_var, 1e-10),
                "variance scaling mismatch at {level:e}: {} vs {expected_var}",
                k.sample_variance()
            );
        }
    }
}

/// Tiny shards (3..=5 points) accumulated independently and merged in a
/// shuffled order must reproduce the single-pass summary.
#[test]
fn tiny_shards_shuffled_merge() {
    let mut rng = Lcg(4242);
    let data: Vec<f64> = (0..5_000)
        .map(|_| 2_000.0 + 300.0 * (rng.lognormal(0.7) - 1.0) + rng.uniform() * 200.0)
        .collect();

    let single: Kurtosis = data.iter().copied().collect();

    let mut shards: Vec<Vec<f64>> = Vec::new();
    let mut i = 0;
    while i < data.len() {
        let size = 3 + (rng.uniform() * 3.0) as usize;
        let end = (i + size).min(data.len());
        shards.push(data[i..end].to_vec());
        i = end;
    }

    let mut order: Vec<usize> = (0..shards.len()).collect();
    for k in (1..order.len()).rev() {
        let j = (rng.next_u64() as usize) % (k + 1);
        order.swap(k, j);
    }

    let mut merged = Kurtosis::new();
    for &idx in &order {
        let shard: Kurtosis = shards[idx].iter().copied().collect();
        merged.merge(&shard);
    }

    assert_eq!(merged.len(), single.len());
    assert!(rel_close(merged.mean(), single.mean(), 1e-12));
    assert!(rel_close(
        merged.sample_variance(),
        single.sample_variance(),
        1e-12
    ));
    assert!(rel_close(merged.skewness(), single.skewness(), 1e-10));
    assert!(rel_close(merged.kurtosis(), single.kurtosis(), 1e-10));
    assert!(rel_close(
        merged.sample_skewness(),
        single.sample_skewness(),
        1e-10
    ));
    assert!(rel_close(
        merged.sample_excess_kurtosis(),
        single.sample_excess_kurtosis(),
        1e-10
    ));
}

/// The exact sequence from `kurtosis::merge` at a split where the two halves
/// end up on different power-of-two scales (mid == 4 in the original report).
#[test]
fn kurtosis_merge_scale_mismatch_split() {
    let sequence: &[f64] = &[1., 2., 3., -4., 5.1, 6.3, 7.3, -8., 9., 1.];
    let total: Kurtosis = sequence.iter().collect();
    let (left, right) = sequence.split_at(4);
    let mut merged: Kurtosis = left.iter().copied().collect();
    merged.merge(&right.iter().copied().collect::<Kurtosis>());
    assert!(rel_close(merged.kurtosis(), total.kurtosis(), 1e-14));
    assert!(rel_close(merged.skewness(), total.skewness(), 1e-14));
}
