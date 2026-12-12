//! Correctness, missing-data and lifecycle tests for the rolling skew/kurtosis machinery.
use watermill::kurtosis::Kurtosis;
use watermill::rolling::Rolling;
use watermill::skew::Skew;
use watermill::stats::{Revertable, Univariate};

struct Rng(u64);
impl Rng {
    fn next_f64(&mut self) -> f64 {
        // xorshift64*
        let mut x = self.0;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        self.0 = x;
        (x.wrapping_mul(0x2545_F491_4F6C_DD1D) >> 11) as f64 / (1u64 << 53) as f64
    }
    fn normal(&mut self) -> f64 {
        let u1 = self.next_f64().max(1e-300);
        let u2 = self.next_f64();
        (-2.0 * u1.ln()).sqrt() * (2.0 * std::f64::consts::PI * u2).cos()
    }
}

/// Independent two-pass reference on the values currently present.
/// Returns `NaN` whenever the window contains a missing observation.
fn reference(xs: &[f64], bias: bool, skew: bool) -> f64 {
    if xs.iter().any(|x| x.is_nan()) {
        return f64::NAN;
    }
    let n = xs.len() as f64;
    if n == 0.0 {
        return if skew { 0.0 } else { -3.0 };
    }
    let mean = xs.iter().sum::<f64>() / n;
    let (mut m2, mut m3, mut m4) = (0.0f64, 0.0f64, 0.0f64);
    for &x in xs {
        let d = x - mean;
        m2 += d * d;
        m3 += d * d * d;
        m4 += d.powi(4);
    }
    if skew {
        if n < 2.0 || m2 == 0.0 {
            return 0.0;
        }
        let g = n.sqrt() * m3 / m2.powf(1.5);
        if bias || n <= 2.0 {
            g
        } else {
            ((n - 1.0) * n).sqrt() / (n - 2.0) * g
        }
    } else {
        if n <= 1.0 {
            return -3.0;
        }
        if n == 2.0 {
            return -2.0;
        }
        if n == 3.0 {
            return -1.5;
        }
        if m2 == 0.0 {
            // Matches the statistic's degenerate convention: -3 biased, otherwise the
            // finite-n correction applied to a zero raw moment.
            return if bias {
                -3.0
            } else {
                -3.0 * (n - 1.0).powi(2) / ((n - 2.0) * (n - 3.0))
            };
        }
        let k = n * m4 / m2.powi(2);
        if bias {
            k - 3.0
        } else {
            1.0 / (n - 2.0) / (n - 3.0)
                * ((n * n - 1.0) * k - 3.0 * (n - 1.0).powi(2))
        }
    }
}

fn close(got: f64, expected: f64) -> bool {
    if got.is_nan() {
        return expected.is_nan();
    }
    (got - expected).abs() <= 1e-6 + 1e-6 * expected.abs()
}

fn assert_close(label: &str, got: f64, expected: f64) {
    assert!(
        close(got, expected),
        "{label}: got {got}, reference {expected}, diff {:e}",
        (got - expected).abs()
    );
}

fn stream(len: usize, seed: u64, nan_every: Option<usize>) -> Vec<f64> {
    let mut rng = Rng(seed);
    (0..len)
        .map(|i| {
            if let Some(step) = nan_every {
                if i % step == step / 2 {
                    return f64::NAN;
                }
            }
            21.0 + 0.3 * rng.normal() + 0.002 * (i % 600) as f64
        })
        .collect()
}

#[test]
fn rolling_matches_reference_on_clean_streams() {
    for bias in [true, false] {
        for window in [50usize, 300, 1000] {
            let data = stream(4000, 0x1234 + window as u64, None);
            let mut skew = Skew::new(bias);
            let mut kurt = Kurtosis::new(bias);
            let mut rs = Rolling::new(&mut skew, window).unwrap();
            let mut rk = Rolling::new(&mut kurt, window).unwrap();
            for (i, &x) in data.iter().enumerate() {
                rs.update(x);
                rk.update(x);
                if i % 37 == 0 || i == data.len() - 1 {
                    let lo = (i + 1).saturating_sub(window);
                    let w = &data[lo..=i];
                    assert_close(
                        &format!("skew bias={bias} w={window} i={i}"),
                        rs.get(),
                        reference(w, bias, true),
                    );
                    assert_close(
                        &format!("kurt bias={bias} w={window} i={i}"),
                        rk.get(),
                        reference(w, bias, false),
                    );
                }
            }
        }
    }
}

#[test]
fn rolling_matches_reference_at_every_single_step() {
    // Dense check: every emitted value, not a sample, against the two-pass reference,
    // using exactly the required tolerance (1e-6 plus one part per million).
    let window = 300;
    let data = stream(3_000, 0x5151, None);
    let mut skew = Skew::new(false);
    let mut kurt = Kurtosis::new(false);
    let mut rs = Rolling::new(&mut skew, window).unwrap();
    let mut rk = Rolling::new(&mut kurt, window).unwrap();
    for (i, &x) in data.iter().enumerate() {
        rs.update(x);
        rk.update(x);
        let lo = (i + 1).saturating_sub(window);
        let w = &data[lo..=i];
        assert_close(&format!("every-step skew i={i}"), rs.get(), reference(w, false, true));
        assert_close(&format!("every-step kurt i={i}"), rk.get(), reference(w, false, false));
    }
}

#[test]
fn rolling_nan_semantics_and_recovery() {
    // NaN spacing (173) exceeds the window (100), so each missing value leaves the window
    // before the next one arrives.
    let window = 100;
    let data = stream(700, 0xabcd, Some(173));
    let mut skew = Skew::new(false);
    let mut kurt = Kurtosis::new(false);
    let mut rs = Rolling::new(&mut skew, window).unwrap();
    let mut rk = Rolling::new(&mut kurt, window).unwrap();
    let mut saw_nan = false;
    let mut recovered = false;
    for (i, &x) in data.iter().enumerate() {
        rs.update(x);
        rk.update(x);
        let lo = (i + 1).saturating_sub(window);
        let w = &data[lo..=i];
        let window_has_nan = w.iter().any(|v| v.is_nan());
        if window_has_nan {
            saw_nan = true;
            assert!(rs.get().is_nan(), "skew must be NaN while a missing value is present");
            assert!(rk.get().is_nan(), "kurtosis must be NaN while a missing value is present");
        } else {
            if saw_nan {
                recovered = true;
            }
            assert_close(&format!("recovered skew i={i}"), rs.get(), reference(w, false, true));
            assert_close(&format!("recovered kurt i={i}"), rk.get(), reference(w, false, false));
        }
    }
    assert!(saw_nan, "test setup must actually observe NaN windows");
    assert!(recovered, "outputs must become finite again after the NaN slides out");
}

#[test]
fn revert_matches_reference_all_the_way_down() {
    for bias in [true, false] {
        // LIFO removal, with missing values mixed into the batch like the undo scenario.
        let mut rng = Rng(0x0bad_ba7c);
        let mut data: Vec<f64> = (0..650).map(|_| 20.0 + 5.0 * rng.normal()).collect();
        for &idx in &[17usize, 233, 401, 640] {
            data[idx] = f64::NAN;
        }
        let mut skew = Skew::new(bias);
        let mut kurt = Kurtosis::new(bias);
        for &x in &data {
            skew.update(x);
            kurt.update(x);
        }
        // Undo from the end one value at a time.
        for removed in 0..data.len() {
            let x = data[data.len() - 1 - removed];
            skew.revert(x).unwrap();
            kurt.revert(x).unwrap();
            let left = &data[..data.len() - 1 - removed];
            assert_close(&format!("lifo skew bias={bias} k={removed}"), skew.get(), reference(left, bias, true));
            assert_close(&format!("lifo kurt bias={bias} k={removed}"), kurt.get(), reference(left, bias, false));
        }

        // FIFO removal (the order a sliding window evicts values).
        let mut skew = Skew::new(bias);
        let mut kurt = Kurtosis::new(bias);
        for &x in &data {
            skew.update(x);
            kurt.update(x);
        }
        for removed in 0..data.len() {
            let x = data[removed];
            skew.revert(x).unwrap();
            kurt.revert(x).unwrap();
            let left = &data[removed + 1..];
            assert_close(&format!("fifo skew bias={bias} k={removed}"), skew.get(), reference(left, bias, true));
            assert_close(&format!("fifo kurt bias={bias} k={removed}"), kurt.get(), reference(left, bias, false));
        }
    }
}

#[test]
fn small_count_identities_and_nearly_constant_data() {
    // Exact identities for one, two and three survivors.
    for bias in [true, false] {
        let mut s = Skew::new(bias);
        let mut k = Kurtosis::new(bias);
        assert_eq!(s.get(), 0.0);
        assert_eq!(k.get(), -3.0);
        s.update(4.0);
        k.update(4.0);
        assert_eq!(s.get(), 0.0);
        assert_eq!(k.get(), -3.0);
        s.update(9.0);
        k.update(9.0);
        assert_eq!(s.get(), 0.0);
        assert_eq!(k.get(), -2.0);
        s.update(2.0);
        k.update(2.0);
        // Three-point excess kurtosis is always -3/2, but the skew is not generally zero.
        assert_eq!(k.get(), -1.5);
        assert_close("three-point skew", s.get(), reference(&[4.0, 9.0, 2.0], bias, true));
        // Undo back down, identities must stay exact.
        k.revert(2.0).unwrap();
        s.revert(2.0).unwrap();
        assert_eq!(k.get(), -2.0);
        assert_eq!(s.get(), 0.0);
        k.revert(9.0).unwrap();
        s.revert(9.0).unwrap();
        assert_eq!(k.get(), -3.0);
    }

    // Constant data never produces NaN/inf from a zero denominator.
    let mut s = Skew::new(false);
    let mut k = Kurtosis::new(false);
    let mut kb = Kurtosis::new(true);
    for _ in 0..500 {
        s.update(7.5);
        k.update(7.5);
        kb.update(7.5);
    }
    assert_eq!(s.get(), 0.0);
    // Biased excess kurtosis of constant data is -3; unbiased mode keeps the historical
    // finite-n correction applied to a zero raw moment.
    assert_eq!(kb.get(), -3.0);
    let n = 500.0_f64;
    let legacy_unbiased = -3.0 * (n - 1.0).powi(2) / ((n - 2.0) * (n - 3.0));
    assert_eq!(k.get(), legacy_unbiased);
    for _ in 0..499 {
        s.revert(7.5).unwrap();
        k.revert(7.5).unwrap();
    }
    assert_eq!(s.get(), 0.0);
    assert_eq!(k.get(), -3.0);
}

#[test]
fn nan_tracking_is_explicit_and_recovers_on_revert() {
    let mut s = Skew::new(false);
    let mut k = Kurtosis::new(false);
    s.update(1.0);
    s.update(2.0);
    k.update(1.0);
    k.update(2.0);
    s.update(f64::NAN);
    k.update(f64::NAN);
    assert!(s.get().is_nan() && k.get().is_nan());
    // Reverting the missing value restores finite output immediately.
    s.revert(f64::NAN).unwrap();
    k.revert(f64::NAN).unwrap();
    assert_eq!(s.get(), 0.0);
    assert_eq!(k.get(), -2.0);
    // Several missing values: each revert releases exactly one.
    for _ in 0..3 {
        s.update(f64::NAN);
        k.update(f64::NAN);
    }
    assert!(s.get().is_nan() && k.get().is_nan());
    s.revert(f64::NAN).unwrap();
    assert!(s.get().is_nan(), "two missing values remain");
    s.revert(f64::NAN).unwrap();
    s.revert(f64::NAN).unwrap();
    k.revert(f64::NAN).unwrap();
    k.revert(f64::NAN).unwrap();
    k.revert(f64::NAN).unwrap();
    assert_eq!(s.get(), 0.0);
    assert_eq!(k.get(), -2.0);
}

#[test]
fn revert_on_empty_keeps_returning_an_error() {
    let mut s = Skew::new(false);
    let mut k = Kurtosis::new(false);
    s.update(1.0);
    k.update(f64::NAN);
    assert!(s.revert(1.0).is_ok());
    assert!(k.revert(f64::NAN).is_ok());
    assert!(s.revert(1.0).is_err());
    assert!(s.revert(f64::NAN).is_err());
    assert!(k.revert(f64::NAN).is_err());
    // The statistic stays usable after the rejected removal.
    s.update(3.0);
    assert_eq!(s.get(), 0.0);
    k.update(5.0);
    assert_eq!(k.get(), -3.0);
}

#[test]
fn serialization_roundtrip_and_legacy_format() {
    let mut s = Skew::new(false);
    let mut k = Kurtosis::new(true);
    for &x in &[1.0f64, 2.0, f64::NAN, 4.0, 5.0] {
        s.update(x);
        k.update(x);
    }
    let json_s = serde_json::to_string(&s).unwrap();
    let json_k = serde_json::to_string(&k).unwrap();
    let s2: Skew<f64> = serde_json::from_str(&json_s).unwrap();
    let k2: Kurtosis<f64> = serde_json::from_str(&json_k).unwrap();
    assert!(s2.get().is_nan() && s.get().is_nan());
    assert!(k2.get().is_nan() && k.get().is_nan());

    // Payload written by the previous struct version (no missing/sum_sq/ops fields) must
    // still deserialize and behave as a statistic that has seen no missing value.
    let legacy = r#"{"central_moments":{"delta":0.1,"sum_delta":2.0,"m2":10.0,"m3":1.0,"m4":30.0,"count":{"count":5.0}},"bias":false}"#;
    let s3: Skew<f64> = serde_json::from_str(legacy).unwrap();
    assert!(s3.get().is_finite());
    let legacy = r#"{"bias":true,"central_moments":{"delta":0.1,"sum_delta":2.0,"m2":10.0,"m3":1.0,"m4":30.0,"count":{"count":5.0}}}"#;
    let k3: Kurtosis<f64> = serde_json::from_str(legacy).unwrap();
    assert!(k3.get().is_finite());
}

#[test]
fn revert_nan_that_was_never_inserted_is_an_error() {
    let mut s = Skew::new(false);
    let mut k = Kurtosis::new(false);
    s.update(1.0);
    k.update(2.0);
    assert!(s.revert(f64::NAN).is_err(), "no missing value present");
    assert!(k.revert(f64::NAN).is_err());
    // State must be untouched by the rejected call.
    assert_eq!(s.get(), 0.0);
    assert_eq!(k.get(), -3.0);
}

#[test]
fn last_finite_removed_while_nan_remains_then_nan_reverts() {
    let mut s = Skew::new(false);
    let mut k = Kurtosis::new(false);
    s.update(1.0);
    s.update(2.0);
    s.update(f64::NAN);
    k.update(1.0);
    k.update(2.0);
    k.update(f64::NAN);
    // Remove both finite values; the missing counter must survive.
    s.revert(1.0).unwrap();
    s.revert(2.0).unwrap();
    k.revert(1.0).unwrap();
    k.revert(2.0).unwrap();
    assert!(s.get().is_nan() && k.get().is_nan(), "NaN still present");
    // Reverting the missing value empties the statistic; one more revert must error.
    s.revert(f64::NAN).unwrap();
    k.revert(f64::NAN).unwrap();
    assert_eq!(s.get(), 0.0);
    assert_eq!(k.get(), -3.0);
    assert!(s.revert(f64::NAN).is_err());
    assert!(k.revert(1.0).is_err());
}

#[test]
fn works_over_f32() {
    let mut s: Skew<f32> = Skew::new(false);
    let mut k: Kurtosis<f32> = Kurtosis::new(false);
    for i in 0..200 {
        let x = (i as f32) * 0.5;
        s.update(x);
        k.update(x);
        if i == 77 {
            s.update(f32::NAN);
            k.update(f32::NAN);
            assert!(s.get().is_nan() && k.get().is_nan());
            s.revert(f32::NAN).unwrap();
            k.revert(f32::NAN).unwrap();
        }
    }
    assert!(s.get().is_finite() && k.get().is_finite());
    s.revert(99.5).unwrap();
    k.revert(99.5).unwrap();
    assert!(s.get().is_finite() && k.get().is_finite());
}

#[test]
#[ignore = "timing-sensitive; run explicitly in release to verify the performance target"]
fn dropout_stream_is_linear_time() {
    use std::time::Instant;
    let data = stream(60_000, 0xfeed, Some(337));
    let window = 1000;
    let mut skew = Skew::new(false);
    let mut kurt = Kurtosis::new(false);
    let mut rs = Rolling::new(&mut skew, window).unwrap();
    let mut rk = Rolling::new(&mut kurt, window).unwrap();
    // Warm up.
    for &x in data.iter().take(2000) {
        rs.update(x);
        rk.update(x);
    }
    let t0 = Instant::now();
    for &x in data.iter().skip(2000) {
        rs.update(x);
        rk.update(x);
        let _ = (rs.get(), rk.get());
    }
    let per_value = t0.elapsed().as_nanos() as f64 / (data.len() - 2000) as f64;
    // The reported baseline was ~10.7 us per value; the target is at least 20x faster.
    assert!(per_value < 535.0, "observed {per_value} ns per value");
}
