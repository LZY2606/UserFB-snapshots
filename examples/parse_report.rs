//! Rough timing report for decimal text <-> BigUint conversion.
//!
//! Generates deterministic decimal strings of several sizes, parses them,
//! formats them back and checks the round trip.
//!
//!     cargo run --release --example parse_report

use num_bigint::BigUint;
use std::time::Instant;

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
}

fn decimal(rng: &mut Rng, len: usize) -> String {
    let mut s = String::with_capacity(len);
    s.push((b'1' + (rng.next() % 9) as u8) as char);
    while s.len() < len {
        s.push((b'0' + (rng.next() % 10) as u8) as char);
    }
    s
}

fn main() {
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);

    println!("{:>9} {:>12} {:>12}", "digits", "parse ms", "format ms");
    for &len in &[2_000usize, 20_000, 100_000, 400_000] {
        let s = decimal(&mut rng, len);

        let t = Instant::now();
        let n: BigUint = s.parse().expect("valid decimal");
        let parse = t.elapsed();

        let t = Instant::now();
        let back = n.to_string();
        let format = t.elapsed();

        assert_eq!(back, s, "round trip mismatch at {} digits", len);
        println!(
            "{:>9} {:>12.3} {:>12.3}",
            len,
            parse.as_secs_f64() * 1e3,
            format.as_secs_f64() * 1e3
        );
    }

    let short: Vec<String> = (0..200_000)
        .map(|i| {
            let len = 1 + (i % 40);
            decimal(&mut rng, len)
        })
        .collect();
    let t = Instant::now();
    let mut acc = 0u64;
    for s in &short {
        let n: BigUint = s.parse().expect("valid decimal");
        acc = acc.wrapping_add(n.bits());
    }
    println!(
        "short numbers: {} parses in {:.3} ms (bits checksum {})",
        short.len(),
        t.elapsed().as_secs_f64() * 1e3,
        acc
    );
}
