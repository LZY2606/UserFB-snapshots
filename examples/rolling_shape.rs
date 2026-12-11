//! Rolling skewness / kurtosis over a few recorded-like streams.
//!
//! For every stream the rolling value is printed next to the value obtained by feeding the
//! current window into a fresh statistic, together with the time spent in the rolling path.
//! `undo` takes a batch of values back out of a statistic one by one.
//!
//! Usage: `rolling_shape [sensor|dropouts|undo] [window]`
use std::time::Instant;

use watermill::kurtosis::Kurtosis;
use watermill::rolling::Rolling;
use watermill::skew::Skew;
use watermill::stats::{Revertable, Univariate};

struct Lcg(u64);
impl Lcg {
    fn next_f64(&mut self) -> f64 {
        self.0 = self
            .0
            .wrapping_mul(6364136223846793005)
            .wrapping_add(1442695040888963407);
        ((self.0 >> 11) as f64) / ((1u64 << 53) as f64)
    }
    fn normal(&mut self) -> f64 {
        let u1 = self.next_f64().max(1e-300);
        let u2 = self.next_f64();
        (-2.0 * u1.ln()).sqrt() * (2.0 * std::f64::consts::PI * u2).cos()
    }
}

fn stream(name: &str) -> (Vec<f64>, usize) {
    let mut rng = Lcg(0x5eed_0000 + name.len() as u64);
    match name {
        // Room temperature probe, one reading per second, a short dropout reported as NaN.
        "sensor" => {
            let v = (0..20_000)
                .map(|i| {
                    if i == 6_000 {
                        f64::NAN
                    } else {
                        21.0 + 0.3 * rng.normal() + 0.002 * ((i % 600) as f64)
                    }
                })
                .collect();
            (v, 300)
        }
        // Outdoor humidity gateway on a flaky link: a reading goes missing every few minutes.
        "dropouts" => {
            let v = (0..60_000)
                .map(|i| {
                    if i % 337 == 200 {
                        f64::NAN
                    } else {
                        62.0 + 6.0 * rng.normal() + 2.0 * (-(rng.next_f64().max(1e-12)).ln())
                    }
                })
                .collect();
            (v, 1_000)
        }
        _ => panic!("unknown stream {name}"),
    }
}

/// A batch of queue-depth samples is ingested by mistake (with a missing reading in it) and
/// then taken back out value by value, while older samples stay in.
fn undo() {
    let mut rng = Lcg(0x0bad_ba7c);
    let kept: Vec<f64> = (0..400).map(|_| 120.0 + 9.0 * rng.normal()).collect();
    let mut wrong: Vec<f64> = (0..250).map(|_| 3.0 + 40.0 * rng.next_f64()).collect();
    wrong[17] = f64::NAN;

    let mut skew: Skew<f64> = Skew::new(false);
    let mut kurt: Kurtosis<f64> = Kurtosis::new(false);
    for &x in kept.iter().chain(wrong.iter()) {
        skew.update(x);
        kurt.update(x);
    }
    println!("== undo: {} kept values, {} values taken back", kept.len(), wrong.len());
    println!("{:>8} {:>14} {:>14} {:>14} {:>14}", "left", "skew", "skew(refit)", "kurt", "kurt(refit)");
    let show = |left: &[f64], s: &Skew<f64>, k: &Kurtosis<f64>| {
        println!(
            "{:>8} {:>14.6e} {:>14.6e} {:>14.6e} {:>14.6e}",
            left.len(), s.get(), refit_skew(left), k.get(), refit_kurt(left)
        );
    };
    for &x in wrong.iter().rev() {
        skew.revert(x).unwrap();
        kurt.revert(x).unwrap();
    }
    show(&kept, &skew, &kurt);
    // keep undoing the oldest samples until one is left
    for (i, &x) in kept.iter().enumerate().take(kept.len() - 1) {
        skew.revert(x).unwrap();
        kurt.revert(x).unwrap();
        let left = &kept[i + 1..];
        if left.len() % 100 == 0 || left.len() <= 3 {
            show(left, &skew, &kurt);
        }
    }
    println!();
}

fn refit_skew(w: &[f64]) -> f64 {
    let mut s: Skew<f64> = Skew::new(false);
    w.iter().for_each(|&x| s.update(x));
    s.get()
}

fn refit_kurt(w: &[f64]) -> f64 {
    let mut k: Kurtosis<f64> = Kurtosis::new(false);
    w.iter().for_each(|&x| k.update(x));
    k.get()
}

fn run(name: &str, window: Option<usize>) {
    let (data, default_window) = stream(name);
    let window = window.unwrap_or(default_window);

    let mut skew: Skew<f64> = Skew::new(false);
    let mut kurt: Kurtosis<f64> = Kurtosis::new(false);
    let mut rs = Rolling::new(&mut skew, window).unwrap();
    let mut rk = Rolling::new(&mut kurt, window).unwrap();

    let step = data.len() / 10;
    let mut rolled = Vec::with_capacity(data.len());
    let t0 = Instant::now();
    for &x in data.iter() {
        rs.update(x);
        rk.update(x);
        rolled.push((rs.get(), rk.get()));
    }
    let elapsed = t0.elapsed();

    println!("== {name}: {} values, window {window}", data.len());
    println!("{:>8} {:>14} {:>14} {:>14} {:>14}", "index", "skew", "skew(refit)", "kurt", "kurt(refit)");
    for i in (step - 1..data.len()).step_by(step) {
        let lo = (i + 1).saturating_sub(window);
        let w = &data[lo..=i];
        println!(
            "{:>8} {:>14.6e} {:>14.6e} {:>14.6e} {:>14.6e}",
            i,
            rolled[i].0,
            refit_skew(w),
            rolled[i].1,
            refit_kurt(w)
        );
    }
    println!(
        "rolling path: {:.3} ms ({:.1} ns per value)\n",
        elapsed.as_secs_f64() * 1e3,
        elapsed.as_nanos() as f64 / data.len() as f64
    );
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let window = args.get(1).map(|w| w.parse().expect("window must be a positive integer"));
    match args.first().map(String::as_str) {
        Some("undo") => undo(),
        Some(name) => run(name, window),
        None => {
            for name in ["sensor", "dropouts"] {
                run(name, None);
            }
            undo();
        }
    }
}
