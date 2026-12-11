//! Event-timestamp index built on `EliasFano`.
//!
//! Simulates half a day of device events (microsecond timestamps): steady traffic,
//! a few buffered flushes where many events land on (almost) the same timestamp,
//! and a few outages without any event. Then it answers "how many events before t",
//! "next event at or after t" and "k-th event" queries and reports the average cost
//! per query for several groups of query positions.
//!
//! Run with `cargo run --release --example event_index`.
use std::time::Instant;

use sucds::mii_sequences::EliasFanoBuilder;
use sucds::Serializable;

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }
}

fn main() {
    let universe: u64 = 43_200_000_000; // 12 h in microseconds
    let mut rng = Rng(0x5eed_1234_abcd);

    let outages: Vec<(u64, u64)> = (0..6)
        .map(|i| {
            let start = 3_000_000_000 + i * 6_500_000_000;
            (start, start + 400_000_000 + rng.below(500_000_000))
        })
        .collect();
    let offline = |t: u64| outages.iter().any(|&(a, b)| a <= t && t < b);

    let mut ts = vec![];
    while ts.len() < 400_000 {
        let t = rng.below(universe);
        if !offline(t) {
            ts.push(t);
        }
    }
    let mut flushes = vec![];
    while flushes.len() < 12 {
        let t = rng.below(universe - 1000);
        if offline(t) {
            continue;
        }
        flushes.push(t);
        for _ in 0..(3_000 + rng.below(12_000)) {
            ts.push(t + rng.below(50));
        }
    }
    ts.sort_unstable();

    let mut b = EliasFanoBuilder::new(universe, ts.len()).unwrap();
    b.extend(ts.iter().copied()).unwrap();
    let ef = b.build().enable_rank();
    println!("events: {}, index size: {} bytes", ts.len(), ef.size_in_bytes());

    let groups: Vec<(&str, Vec<u64>)> = vec![
        ("anywhere", (0..2000).map(|_| rng.below(universe)).collect()),
        ("around flushes", (0..2000).map(|i| flushes[i % flushes.len()] + rng.below(60)).collect()),
        ("around outages", (0..2000).map(|i| outages[i % outages.len()].1 + rng.below(1000)).collect()),
    ];

    let time = |name: &str, f: &dyn Fn() -> u64| {
        let t0 = Instant::now();
        let acc = f();
        let ns = t0.elapsed().as_nanos() as f64 / 2000.0;
        println!("  {name:<30} {ns:>10.1} ns/query   (checksum {acc})");
    };
    for (gname, vals) in &groups {
        println!("queries {gname}:");
        time("events before t", &|| vals.iter().map(|&v| ef.rank(v).unwrap() as u64).sum());
        time("next event at/after t", &|| vals.iter().map(|&v| ef.successor(v).unwrap_or(0)).sum());
        let ks: Vec<usize> = vals.iter().map(|&v| ef.rank(v).unwrap().min(ts.len() - 1)).collect();
        time("k-th event", &|| ks.iter().map(|&k| ef.select(k).unwrap()).sum());
    }
}
