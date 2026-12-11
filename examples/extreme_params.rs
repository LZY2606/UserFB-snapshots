//! Sampling sanity report for parameters coming out of the nightly fits.
//!
//! For each fitted parameter set we draw a fixed-seed batch and print a few
//! summary numbers next to the closed-form value of the same quantity.
use rand::SeedableRng;
use rand_xoshiro::Xoshiro256Plus;
use rv::dist::{Gev, InvGaussian, Kumaraswamy, VonMises};
use rv::prelude::*;
use std::sync::mpsc;
use std::time::Duration;

const N: usize = 200_000;

fn wrap(d: f64) -> f64 {
    let t = std::f64::consts::TAU;
    let r = d.rem_euclid(t);
    if r > std::f64::consts::PI { r - t } else { r }
}

fn wind_direction(mu: f64, k: f64, rng: &mut Xoshiro256Plus) {
    let vm = VonMises::new(mu, k).unwrap();
    let xs: Vec<f64> = vm.sample(N, rng);
    let sd = (xs.iter().map(|x| wrap(x - mu).powi(2)).sum::<f64>()
        / N as f64)
        .sqrt();
    println!(
        "wind  k={k:<8e} angular sd={sd:.3e}  expected~{:.3e}",
        1.0 / k.sqrt()
    );
}

fn wind_direction_flat(k: f64) {
    let (tx, rx) = mpsc::channel();
    std::thread::spawn(move || {
        let mut rng = Xoshiro256Plus::seed_from_u64(11);
        let vm = VonMises::new(0.3, k).unwrap();
        let xs: Vec<f64> = vm.sample(1000, &mut rng);
        let _ = tx.send(xs.len());
    });
    match rx.recv_timeout(Duration::from_secs(3)) {
        Ok(n) => println!("wind  k={k:<8e} drew {n} angles"),
        Err(_) => println!("wind  k={k:<8e} no result after 3 s"),
    }
}

fn first_passage(mu: f64, lambda: f64, rng: &mut Xoshiro256Plus) {
    let ig = InvGaussian::new(mu, lambda).unwrap();
    let xs: Vec<f64> = ig.sample(N, rng);
    let bad = xs.iter().filter(|x| !(x.is_finite() && **x > 0.0)).count();
    let mut ok: Vec<f64> = xs.into_iter().filter(|x| x.is_finite() && *x > 0.0).collect();
    ok.sort_by(|a, b| a.partial_cmp(b).unwrap());
    println!(
        "fpt   mu={mu:<6} lambda={lambda:<8e} zero/negative/inf={bad:<6} median={:.3e}",
        ok.get(ok.len() / 2).copied().unwrap_or(f64::NAN)
    );
}

fn yield_ratio(a: f64, b: f64, rng: &mut Xoshiro256Plus) {
    let ku = Kumaraswamy::new(a, b).unwrap();
    let xs: Vec<f64> = ku.sample(N, rng);
    let zeros = xs.iter().filter(|x| **x == 0.0).count();
    let mean = xs.iter().sum::<f64>() / N as f64;
    // with a = 1 the mean is 1/(b+1)
    println!(
        "yield a={a} b={b:<8e} exact zeros={zeros:<6} mean*(b+1)={:.4}",
        mean * (b + 1.0)
    );
}

fn annual_max(shape: f64, rng: &mut Xoshiro256Plus) {
    let g = Gev::new(0.0, 1.0, shape).unwrap();
    let mut xs: Vec<f64> = g.sample(N, rng);
    xs.sort_by(|a, b| a.partial_cmp(b).unwrap());
    xs.dedup();
    println!(
        "rain  shape={shape:<8e} distinct values={} of {N}",
        xs.len()
    );
}

fn main() {
    let mut rng = Xoshiro256Plus::seed_from_u64(2026);
    for k in [4.0, 300.0, 2_000.0, 1.0e5] {
        wind_direction(1.0, k, &mut rng);
    }
    for k in [1.0e-3, 1.0e-10] {
        wind_direction_flat(k);
    }
    for lambda in [1.0, 1.0e-4, 1.0e-9] {
        first_passage(1.0, lambda, &mut rng);
    }
    for b in [5.0, 1.0e8, 1.0e16] {
        yield_ratio(1.0, b, &mut rng);
    }
    for shape in [0.1, 1.0e-6, 1.0e-15] {
        annual_max(shape, &mut rng);
    }
    std::process::exit(0);
}
