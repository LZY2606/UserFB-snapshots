//! Smooth a synthetic N x N measurement grid and report how long it takes.
//!
//! Usage: cargo run --release --example grid_smooth -- [N] [repeats]
//!
//! The grid uses slightly irregular spacing on both axes, similar to a
//! surface scan, and the default (automatic) smoothing parameter per axis.
use std::time::Instant;

use csaps::GridCubicSmoothingSpline;
use ndarray::{Array1, Array2};

fn main() {
    let mut args = std::env::args().skip(1);
    let n: usize = args.next().map(|s| s.parse().unwrap()).unwrap_or(600);
    let repeats: usize = args.next().map(|s| s.parse().unwrap()).unwrap_or(3);

    let x0 = Array1::from_shape_fn(n, |i| i as f64 * 0.7 + ((i * 7919) % 13) as f64 * 0.01);
    let x1 = Array1::from_shape_fn(n, |i| i as f64 * 1.3 + ((i * 104_729) % 17) as f64 * 0.01);
    let y = Array2::from_shape_fn((n, n), |(i, j)| {
        (i as f64 * 0.05).sin() * (j as f64 * 0.03).cos() + ((i * 31 + j * 17) % 101) as f64 * 1e-3
    });
    let x = vec![x0.view(), x1.view()];

    let mut best = f64::INFINITY;
    let mut checksum = 0.0;
    for _ in 0..repeats {
        let t = Instant::now();
        let s = GridCubicSmoothingSpline::new(&x, &y).make().unwrap();
        best = best.min(t.elapsed().as_secs_f64());
        checksum = s.spline().unwrap().coeffs().sum();
    }
    println!(
        "grid {}x{}: best make time {:.1} ms (coeff checksum {:.6e})",
        n,
        n,
        best * 1e3,
        checksum
    );
}
