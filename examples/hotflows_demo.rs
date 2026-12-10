//! Replays a synthetic edge-router trace through `HotFlows` and compares the
//! reported numbers with exact per-flow totals.
//!
//! cargo run --release --example hotflows_demo [seed]

use count_min_sketch::hotflows::HotFlows;
use std::collections::HashMap;
use std::time::Instant;

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn unit(&mut self) -> f64 {
        (self.next() >> 11) as f64 / (1u64 << 53) as f64
    }
}

fn flow_name(i: u64) -> String {
    format!(
        "tcp 10.{}.{}.{}:{} -> 172.16.{}.{}:443",
        (i >> 16) & 255,
        (i >> 8) & 255,
        i & 255,
        1024 + (i * 7919) % 60000,
        (i * 31) % 256,
        (i * 17) % 256
    )
}

fn main() {
    let seed: u64 = std::env::args().nth(1).and_then(|s| s.parse().ok()).unwrap_or(7);
    let mut rng = Rng(0x9e3779b97f4a7c15 ^ seed);
    let mut hf = HotFlows::<String>::new(2_000_000, 0.995, 1000.0, 50).unwrap();
    let mut exact: HashMap<String, u64> = HashMap::new();

    // 400k packets from ~20k long-lived flows (heavy tailed), interleaved
    // with a port scan: 600k single small packets from distinct sources.
    let mut events: Vec<(u64, u32)> = Vec::new();
    for _ in 0..400_000 {
        let u = rng.unit();
        let f = ((1.0 / (u + 1e-9)).powf(0.9) as u64) % 20_000;
        events.push((f, 64 + (rng.next() % 1437) as u32));
    }
    for s in 0..600_000u64 {
        events.push((1_000_000 + s, 60));
    }
    for i in (1..events.len()).rev() {
        let j = (rng.next() % (i as u64 + 1)) as usize;
        events.swap(i, j);
    }
    let names: Vec<String> = events.iter().map(|e| flow_name(e.0)).collect();

    let t0 = Instant::now();
    for (i, e) in events.iter().enumerate() {
        hf.record(&names[i], e.1);
    }
    let dt = t0.elapsed();
    for (i, e) in events.iter().enumerate() {
        *exact.entry(names[i].clone()).or_insert(0) += e.1 as u64;
    }

    let mut under = 0usize;
    let mut worst = 0u64;
    for (k, &t) in &exact {
        let e = hf.estimate(k) as u64;
        if e < t {
            under += 1;
            worst = worst.max(t - e);
        }
    }
    let top = hf.top();
    let cold = top
        .iter()
        .filter(|(k, _)| exact.get(k).copied().unwrap_or(0) <= 60)
        .count();
    println!(
        "events={} flows={} record: {:.0} ns/event",
        events.len(),
        exact.len(),
        dt.as_nanos() as f64 / events.len() as f64
    );
    println!(
        "flows reported below their real byte count: {} (worst short by {} bytes)",
        under, worst
    );
    println!("hot list: {} entries, {} of them single-packet scan flows", top.len(), cold);
    for (k, c) in top.iter().take(8) {
        println!("  {:>9} reported {:>9} real  {}", c, exact.get(k).copied().unwrap_or(0), k);
    }
}
