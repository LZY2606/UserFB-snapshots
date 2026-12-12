//! Regression tests for extreme-parameter sampling of the four distributions
//! used by the offline parameter scan:
//!
//! - `VonMises` (wind direction, concentration `k`)
//! - `InvGaussian` (first passage time, `mu`, `lambda`)
//! - `Kumaraswamy` (yield ratio, `a`, `b`)
//! - `Gev` (annual extreme precipitation, `loc`, `scale`, `shape`)
//!
//! The tests are deterministic (fixed seeds) and use tolerances wide enough
//! for finite Monte Carlo but tight enough to catch the original failure
//! modes: order-of-magnitude wrong spread, boundary/non-finite samples,
//! staircase quantization and non-termination.
use rand::SeedableRng;
use rand_xoshiro::Xoshiro256Plus;
use rv::dist::{Gev, InvGaussian, Kumaraswamy, VonMises};
use rv::prelude::*;

fn rng(seed: u64) -> Xoshiro256Plus {
    Xoshiro256Plus::seed_from_u64(seed)
}

fn mean(xs: &[f64]) -> f64 {
    xs.iter().sum::<f64>() / xs.len() as f64
}

fn variance(xs: &[f64]) -> f64 {
    let m = mean(xs);
    xs.iter().map(|x| (x - m).powi(2)).sum::<f64>() / xs.len() as f64
}

fn wrapped_sd(xs: &[f64], mu: f64) -> f64 {
    let tau = std::f64::consts::TAU;
    let acc: f64 = xs
        .iter()
        .map(|x| {
            let mut d = (x - mu).rem_euclid(tau);
            if d > std::f64::consts::PI {
                d -= tau;
            }
            d * d
        })
        .sum();
    (acc / xs.len() as f64).sqrt()
}

fn sorted_median(xs: &[f64]) -> f64 {
    let mut xs = xs.to_vec();
    xs.sort_by(|a, b| a.partial_cmp(b).unwrap());
    xs[xs.len() / 2]
}

fn bisect_cdf(
    cdf: impl Fn(f64) -> f64,
    target: f64,
    mut lo: f64,
    mut hi: f64,
) -> f64 {
    for _ in 0..80 {
        let mid = (lo + hi) / 2.0;
        if cdf(mid) < target {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    (lo + hi) / 2.0
}

const TAU: f64 = std::f64::consts::TAU;
const GAMMA: f64 = 0.577_215_664_901_532_9;
const PI2_OVER_6: f64 = std::f64::consts::PI * std::f64::consts::PI / 6.0;

#[test]
fn vonmises_extreme_k_has_correct_spread_and_support() {
    // The high-k branch used the normal scale 1/k instead of 1/sqrt(k),
    // making samples orders of magnitude too narrow.
    for (k, rel_tol) in [(2_000.0_f64, 0.03), (1.0e5, 0.02)] {
        let vm = VonMises::new(1.0, k).unwrap();
        let mut r = rng(vm_k_seed(k));
        let xs: Vec<f64> = vm.sample(100_000, &mut r);

        assert!(xs.iter().all(|x| x.is_finite() && vm.supports(x)));
        let sd = wrapped_sd(&xs, 1.0);
        let expected = (1.0 / k).sqrt();
        let err = (sd - expected).abs() / expected;
        assert!(
            err < rel_tol,
            "k={k}: angular sd {sd:.6e} vs expected {expected:.6e} (err {err:.2e})"
        );
    }
}

#[test]
fn vonmises_tiny_k_terminates_and_is_uniform_like() {
    // k ~ 1e-10 used to send the Best-Fisher rejection loop into a NaN
    // infinite loop (rho collapsed to 0, r to infinity).
    let vm = VonMises::new(0.3, 1.0e-10).unwrap();
    let mut r = rng(77);
    let xs: Vec<f64> = vm.sample(4_000, &mut r);
    assert_eq!(xs.len(), 4_000);
    assert!(xs.iter().all(|x| x.is_finite() && (0.0..=TAU).contains(x)));

    // Tiny concentration is close to uniform: circular mean resultant length
    // must be small, and the wrapped sd near the uniform value pi/sqrt(3).
    let r_len = {
        let c =
            xs.iter().map(|x| (x - 0.3).cos()).sum::<f64>() / xs.len() as f64;
        let s =
            xs.iter().map(|x| (x - 0.3).sin()).sum::<f64>() / xs.len() as f64;
        c.hypot(s)
    };
    assert!(
        r_len < 0.05,
        "tiny-k resultant length {r_len} unexpectedly large"
    );
    let sd = wrapped_sd(&xs, 0.3);
    let uniform_sd = std::f64::consts::PI / 3.0_f64.sqrt();
    assert!((sd - uniform_sd).abs() / uniform_sd < 0.05, "sd={sd}");

    // Exactly zero concentration is the uniform distribution.
    let vm0 = VonMises::new(0.0, 0.0).unwrap();
    let mut r = rng(78);
    let xs0: Vec<f64> = vm0.sample(4_000, &mut r);
    assert!(xs0.iter().all(|x| x.is_finite() && (0.0..=TAU).contains(x)));
}

#[test]
fn invgaussian_extreme_lambda_is_positive_finite_and_median_matches() {
    // Catastrophic cancellation in the MSH candidate produced 0, negative
    // and inf draws for mu=1, lambda=1e-9 (tens of thousands per batch).
    let ig = InvGaussian::new(1.0, 1.0e-9).unwrap();
    let mut r = rng(2026);
    let xs: Vec<f64> = ig.sample(100_000, &mut r);

    let bad = xs.iter().filter(|x| !(x.is_finite() && **x > 0.0)).count();
    assert_eq!(bad, 0, "{bad} non-finite/non-positive IG draws");
    assert!(xs.iter().all(|x| ig.supports(x)));

    let sample_med = sorted_median(&xs);
    let theory_med = bisect_cdf(|x| ig.cdf(&x), 0.5, 1.0e-12, 1.0);
    let rel = (sample_med - theory_med).abs() / theory_med;
    assert!(
        rel < 0.15,
        "median {sample_med:.3e} vs CDF root {theory_med:.3e}"
    );
}

#[test]
fn invgaussian_regular_moments_unchanged() {
    let ig = InvGaussian::new(1.2, 3.4).unwrap();
    let mut r = rng(4242);
    let xs: Vec<f64> = ig.sample(100_000, &mut r);
    let m = mean(&xs);
    let v = variance(&xs);
    assert!((m - 1.2).abs() < 0.03, "mean {m}");
    let vth = 1.2_f64.powi(3) / 3.4;
    assert!((v - vth).abs() / vth < 0.08, "var {v} vs {vth}");
    assert!(xs.iter().all(|x| x.is_finite() && *x > 0.0));
}

#[test]
fn kumaraswamy_extreme_b_has_no_boundary_mass_and_right_mean() {
    // b=1e16 made the inner inverse-CDF difference cancel, so ~43% of
    // draws were exactly 0 and the batch mean was biased.
    let ku = Kumaraswamy::new(1.0, 1.0e16).unwrap();
    let mut r = rng(2026);
    let xs: Vec<f64> = ku.sample(100_000, &mut r);

    assert!(xs.iter().all(|x| x.is_finite() && *x > 0.0 && *x < 1.0));
    let zeros = xs.iter().filter(|x| **x == 0.0).count();
    assert_eq!(zeros, 0, "{zeros} exact zeros");

    let m = mean(&xs);
    // K(1, b) = Beta(1, b), mean 1/(b+1); b+1 rounds to b in f64 here.
    let scaled = m * 1.0e16;
    assert!((scaled - 1.0).abs() < 0.05, "mean*b = {scaled}");
    let mth: f64 = ku.mean().unwrap();
    assert!((mth - 1.0e-16).abs() / 1.0e-16 < 1.0e-6, "trait mean {mth}");
}

#[test]
fn kumaraswamy_extreme_a_has_no_upper_boundary_mass() {
    let ku = Kumaraswamy::new(1.0e16, 1.0).unwrap();
    let mut r = rng(909);
    let xs: Vec<f64> = ku.sample(100_000, &mut r);
    assert!(xs.iter().all(|x| x.is_finite() && *x > 0.0 && *x < 1.0));
    let ones = xs.iter().filter(|x| **x >= 1.0).count();
    assert_eq!(ones, 0, "{ones} draws at/above 1");
    let m = mean(&xs);
    assert!((m - 1.0).abs() < 1.0e-12, "mean {m}");
}

#[test]
fn kumaraswamy_regular_moments_and_invcdf_roundtrip() {
    let ku = Kumaraswamy::new(2.1, 3.4).unwrap();
    let mut r = rng(31337);
    let xs: Vec<f64> = ku.sample(100_000, &mut r);
    let mth: f64 = ku.mean().unwrap();
    let m = mean(&xs);
    assert!((m - mth).abs() / mth < 0.02, "sample mean {m} vs {mth}");

    for &p in &[0.01_f64, 0.25, 0.5, 0.9, 0.99] {
        let x: f64 = ku.invcdf(p);
        assert!(
            (ku.cdf(&x) - p).abs() < 1.0e-10,
            "invcdf/cdf roundtrip at {p}"
        );
    }
}

#[test]
fn gev_tiny_shape_is_smooth_with_gumbel_moments() {
    // xi=1e-15 made (e^(-xi)-1)/xi quantize onto a ~0.2-spaced staircase
    // (74 distinct values in 200k) and broke the trait mean/variance.
    let g = Gev::new(0.0, 1.0, 1.0e-15).unwrap();
    let mut r = rng(2026);
    let xs: Vec<f64> = g.sample(100_000, &mut r);

    let mut sorted = xs.clone();
    sorted.sort_by(|a, b| a.partial_cmp(b).unwrap());
    sorted.dedup();
    assert!(
        sorted.len() > 99_000,
        "only {} distinct values",
        sorted.len()
    );

    let m = mean(&xs);
    let v = variance(&xs);
    assert!((m - GAMMA).abs() < 0.03, "mean {m} vs gamma");
    assert!(
        (v - PI2_OVER_6).abs() / PI2_OVER_6 < 0.08,
        "var {v} vs pi^2/6"
    );

    let mth: f64 = g.mean().unwrap();
    let vth: f64 = g.variance().unwrap();
    assert!((mth - GAMMA).abs() < 1.0e-12, "trait mean {mth}");
    assert!(
        (vth - PI2_OVER_6).abs() / PI2_OVER_6 < 1.0e-10,
        "trait var {vth}"
    );

    // The negative near-zero shape must behave the same.
    let gm = Gev::new(0.0, 1.0, -1.0e-15).unwrap();
    let mneg: f64 = gm.mean().unwrap();
    assert!(
        (mneg - GAMMA).abs() < 1.0e-12,
        "negative tiny-shape mean {mneg}"
    );
}

#[test]
fn gev_extreme_shapes_remain_finite_and_supported() {
    for &xi in &[1.0e15_f64, -1.0e15, 1.0e300, -1.0e300, 0.9, -0.9, 0.1, -0.5] {
        let g = Gev::new(0.0, 1.0, xi).unwrap();
        let mut r = rng(xi.to_bits().wrapping_mul(0x9e37_79b9_7f4a_7c15));
        for _ in 0..2_000 {
            let x: f64 = g.draw(&mut r);
            assert!(x.is_finite(), "xi={xi} produced non-finite {x}");
            assert!(g.supports(&x), "xi={xi} produced {x} outside support");
        }
    }
    // Extreme location/scale combinations.
    let g = Gev::new(1.0e300, 1.0e300, 1.0e-15).unwrap();
    let mut r = rng(5);
    for _ in 0..1_000 {
        let x: f64 = g.draw(&mut r);
        assert!(x.is_finite() && g.supports(&x));
    }
}

#[test]
fn extreme_parameter_legality_sweep_all_distributions() {
    let vm_ks = [
        1.0e-20_f64,
        1.0e-10,
        1.0e-3,
        1e-2,
        0.25,
        1.0,
        700.0,
        701.0,
        1e5,
        1e300,
    ];
    for &k in &vm_ks {
        let vm = VonMises::new(1.0, k).unwrap();
        let mut r = rng(k.to_bits());
        for _ in 0..500 {
            let x: f64 = vm.draw(&mut r);
            assert!(x.is_finite() && vm.supports(&x), "VM k={k} x={x}");
        }
    }

    for &(mu, lambda) in &[
        (1.0_f64, 1.0e-9),
        (1.0, 1.0e-300),
        (1.0e-300, 1.0e300),
        (1.0e300, 1.0e-300),
        (1.0e10, 1.0e-4),
    ] {
        let ig = InvGaussian::new(mu, lambda).unwrap();
        let mut r = rng(mu.to_bits() ^ lambda.to_bits());
        for _ in 0..500 {
            let x: f64 = ig.draw(&mut r);
            assert!(x.is_finite() && x > 0.0, "IG mu={mu} lam={lambda} x={x}");
        }
    }

    for &(a, b) in &[
        (1.0_f64, 1.0e16),
        (1.0, 1.0e300),
        (1.0e16, 1.0),
        (1.0e300, 1.0),
        (0.5, 0.5),
        (1e-10, 1e10),
    ] {
        let ku = Kumaraswamy::new(a, b).unwrap();
        let mut r = rng(a.to_bits() ^ b.to_bits());
        for _ in 0..500 {
            let x: f64 = ku.draw(&mut r);
            assert!(
                x.is_finite() && x > 0.0 && x < 1.0,
                "KU a={a} b={b} x={x}"
            );
        }
    }
}

fn vm_k_seed(k: f64) -> u64 {
    k.to_bits().wrapping_mul(0x9e37_79b9_7f4a_7c15) ^ 0x5151
}
