//! Quantile round-trip report for the gamma family.
//!
//! For each distribution and probability it prints the quantile, how far the
//! tail probability evaluated at that quantile lands from the requested one
//! (lower tail through `cdf`, upper tail through `sf`), and the wall time of a
//! single `inverse_cdf` call. `x_err` divides the tail error by the tail's
//! sensitivity to `x` (`x * pdf(x) / tail`), i.e. it estimates the relative
//! error of the quantile itself.
//!
//!     cargo run --release --example quantile_report

use statrs::distribution::{ChiSquared, Continuous, ContinuousCDF, Gamma};
use std::time::Instant;

fn report<D: ContinuousCDF<f64, f64> + Continuous<f64, f64>>(name: &str, d: &D) {
    let ps = [
        1e-60,
        1e-12,
        0.025,
        0.5,
        0.975,
        1.0 - 1.0 / (1u64 << 36) as f64,
        1.0 - 1.0 / (1u64 << 51) as f64,
    ];
    for &p in &ps {
        let t = Instant::now();
        let x = d.inverse_cdf(p);
        let us = t.elapsed().as_secs_f64() * 1e6;
        let (tail, want) = if p <= 0.5 { (d.cdf(x), p) } else { (d.sf(x), 1.0 - p) };
        let rel = ((tail - want) / want).abs();
        let sensitivity = (x * d.pdf(x) / want).max(1.0);
        println!(
            "{name:<18} p={p:<22e} x={x:<24e} tail_err={rel:<9.2e} x_err={:<9.2e} {us:>8.1} us",
            rel / sensitivity
        );
    }
}

fn main() {
    report("Gamma(0.6, 1)", &Gamma::new(0.6, 1.0).unwrap());
    report("Gamma(45, 2)", &Gamma::new(45.0, 2.0).unwrap());
    report("Gamma(2.5e4, 1)", &Gamma::new(2.5e4, 1.0).unwrap());
    report("Gamma(8e6, 0.01)", &Gamma::new(8e6, 0.01).unwrap());
    report("ChiSquared(1.5e5)", &ChiSquared::new(1.5e5).unwrap());
    report("ChiSquared(2e9)", &ChiSquared::new(2e9).unwrap());
}
