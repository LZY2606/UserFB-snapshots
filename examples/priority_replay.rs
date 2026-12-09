// Prioritized replay buffer soak.
//
// A replay buffer keeps one priority per stored transition and draws training
// batches proportionally to those priorities; after each training step the
// priorities of the drawn transitions are refreshed. The intended priorities
// are tracked on the side (in f64) so the sampler can be compared against them.
//
// Usage: cargo run --release --example priority_replay [capacity] [steps]

use rand::distr::Distribution;
use rand::distr::weighted::WeightedIndex;
use rand::rngs::Xoshiro256PlusPlus;
use rand::{RngExt, SeedableRng};
use std::time::Instant;

const BATCH: usize = 64;

fn priority<R: RngExt>(rng: &mut R) -> f32 {
    // TD-error style priorities: mostly around 1, heavy right tail.
    let u: f64 = rng.random_range(1e-12..1.0);
    let v: f64 = rng.random::<f64>();
    let z = (-2.0 * u.ln()).sqrt() * (2.0 * std::f64::consts::PI * v).cos();
    (1.5 * z).exp() as f32
}

fn report(label: &str, dist: &WeightedIndex<f32>, intended: &[f64]) {
    let mut worst = 0.0f64;
    let mut worst_i = 0;
    for (i, w) in dist.weights().enumerate() {
        let rel = ((w as f64) - intended[i]).abs() / intended[i].max(f64::MIN_POSITIVE);
        if rel > worst {
            worst = rel;
            worst_i = i;
        }
    }
    let sum: f64 = intended.iter().sum();
    println!(
        "{label:>10}  total {:>14.4} (intended {:>14.4})  worst slot {:>6}: {:.4e} vs {:.4e} ({:+.2}%)",
        dist.total_weight(),
        sum,
        worst_i,
        dist.weight(worst_i).unwrap(),
        intended[worst_i],
        100.0 * ((dist.weight(worst_i).unwrap() as f64) - intended[worst_i]) / intended[worst_i],
    );
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let capacity: usize = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(1 << 16);
    let steps: usize = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(4000);

    let mut rng = Xoshiro256PlusPlus::seed_from_u64(2026);
    let init: Vec<f32> = (0..capacity).map(|_| priority(&mut rng)).collect();
    let mut intended: Vec<f64> = init.iter().map(|&p| p as f64).collect();
    let mut dist = WeightedIndex::new(init).unwrap();
    report("start", &dist, &intended);

    let mut batch = Vec::with_capacity(BATCH);
    let mut fresh = Vec::with_capacity(BATCH);
    let mut drawn = 0usize;
    let t0 = Instant::now();
    for step in 1..=steps {
        batch.clear();
        for _ in 0..BATCH {
            batch.push(dist.sample(&mut rng));
        }
        drawn += batch.len();
        batch.sort_unstable();
        batch.dedup();
        fresh.clear();
        for _ in 0..batch.len() {
            fresh.push(priority(&mut rng));
        }
        let pairs: Vec<(usize, &f32)> = batch.iter().copied().zip(fresh.iter()).collect();
        dist.update_weights(&pairs).unwrap();
        for (&i, &p) in batch.iter().zip(fresh.iter()) {
            intended[i] = p as f64;
        }
        if step % (steps / 4).max(1) == 0 {
            report(&format!("step {step}"), &dist, &intended);
        }
    }
    let ns = t0.elapsed().as_nanos() as f64 / drawn as f64;
    println!("train loop: {drawn} transitions drawn, {ns:.1} ns per drawn transition (incl. priority refresh)");

    // How often does each quarter of the buffer get drawn, compared with its share
    // of the intended priority mass?
    let n_draw = 2_000_000;
    let mut hits = [0usize; 4];
    for _ in 0..n_draw {
        hits[dist.sample(&mut rng) * 4 / capacity] += 1;
    }
    let total: f64 = intended.iter().sum();
    for q in 0..4 {
        let mass: f64 = intended[q * capacity / 4..(q + 1) * capacity / 4].iter().sum();
        let expect = mass / total * n_draw as f64;
        let z = (hits[q] as f64 - expect) / expect.sqrt();
        println!("quarter {q}: drawn {:>8}  expected {:>10.1}  z {:+.1}", hits[q], expect, z);
    }

    // A transition that briefly gets a huge priority and is then reset.
    let mut d64 = WeightedIndex::new(vec![1.0f64; 1000]).unwrap();
    d64.update_weights(&[(0, &1e17)]).unwrap();
    d64.update_weights(&[(0, &1.0)]).unwrap();
    let w: Vec<f64> = d64.weights().take(6).collect();
    println!("after a transient outlier: total {} first weights {:?}", d64.total_weight(), w);
}
