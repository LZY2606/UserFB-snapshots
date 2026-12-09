//! Dispersion summaries the way the diagnostics jobs compute them.
//!
//! 1. Importance weights: the same weights summarized at different overall
//!    levels (unnormalized weights are often very small).
//! 2. Latency shards: per-shard estimators merged into one summary, next to a
//!    single pass over the same samples.
//!
//! Run with `cargo run --release --example weight_rollup`.

use average::Merge;
#[cfg(any(feature = "std", feature = "libm"))]
use average::Kurtosis;
use std::time::Instant;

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
}

#[cfg(any(feature = "std", feature = "libm"))]
fn summarize(label: &str, k: &Kurtosis) {
    println!(
        "{:<24} n={:>7}  mean={:<13.6e} sd={:<13.6e} skew={:<14.9} kurt={:.9}",
        label,
        k.len(),
        k.mean(),
        k.sample_variance().sqrt(),
        k.skewness(),
        k.kurtosis()
    );
}

#[cfg(any(feature = "std", feature = "libm"))]
fn main() {
    let mut rng = Lcg(2026);

    println!("# importance weights, same weights at different levels");
    let weights: Vec<f64> = (0..200_000).map(|_| rng.lognormal(1.5)).collect();
    for &level in &[1.0, 1e-30, 1e-120] {
        let start = Instant::now();
        let k: Kurtosis = weights.iter().map(|&w| w * level).collect();
        let ms = start.elapsed().as_secs_f64() * 1e3;
        summarize(&format!("weights x {:e}", level), &k);
        println!("{:<24} {:.1} ms", "", ms);
    }

    println!("# latency shards (us), merged vs single pass");
    let mut all = Vec::new();
    let mut shards = Vec::new();
    for s in 0..64 {
        let base = 2_000.0 + 15.0 * s as f64;
        let spread = if s % 4 == 0 { 400.0 } else { 25.0 };
        let v: Vec<f64> = (0..500 + 37 * s)
            .map(|_| base + spread * (rng.lognormal(0.7) - 1.0))
            .collect();
        shards.push(v.iter().collect::<Kurtosis>());
        all.extend(v);
    }
    let single: Kurtosis = all.iter().collect();
    let mut merged = Kurtosis::new();
    for p in &shards {
        merged.merge(p);
    }
    summarize("single pass", &single);
    summarize("merged shards", &merged);
}

// The moment estimators are only built with the `std` or `libm` feature.
#[cfg(not(any(feature = "std", feature = "libm")))]
fn main() {
    eprintln!("the weight_rollup example requires the `std` or `libm` feature");
}
