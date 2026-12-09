//! Replays stored records through the one-shot decode API, the way the
//! message store does it, and reports what happens plus per-record cost.
//!
//!   cargo run --release --example record_replay            # samples + throughput
//!   cargo run --release --example record_replay -- --capi samples/flipped_header.lion lion 333

use density_rs::algorithms::chameleon::chameleon::Chameleon;
use density_rs::algorithms::cheetah::cheetah::Cheetah;
use density_rs::algorithms::lion::lion::Lion;
use density_rs::codec::codec::Codec;
use std::panic::{catch_unwind, AssertUnwindSafe};

unsafe extern "C" {
    fn clock() -> u64; // process CPU time, CLOCKS_PER_SEC = 1_000_000
}

fn one_shot(algo: &str, input: &[u8], output: &mut [u8]) -> Result<usize, String> {
    match algo {
        "chameleon" => Chameleon::decode(input, output).map_err(|e| e.to_string()),
        "cheetah" => Cheetah::decode(input, output).map_err(|e| e.to_string()),
        "lion" => Lion::decode(input, output).map_err(|e| e.to_string()),
        _ => Err(format!("unknown algorithm {algo}")),
    }
}

fn encode(algo: &str, input: &[u8]) -> Vec<u8> {
    let mut out = vec![0u8; Lion::safe_encode_buffer_size(input.len()) + Chameleon::safe_encode_buffer_size(input.len())];
    let n = match algo {
        "chameleon" => Chameleon::encode(input, &mut out).unwrap(),
        "cheetah" => Cheetah::encode(input, &mut out).unwrap(),
        _ => Lion::encode(input, &mut out).unwrap(),
    };
    out.truncate(n);
    out
}

fn records() -> Vec<Vec<u8>> {
    let mut v = Vec::new();
    let mut x: u64 = 0x2545F4914F6CDD1D;
    for i in 0..2000usize {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        let len = 64 + (x % 4000) as usize / if i % 3 == 0 { 1 } else { 6 };
        let mut s = String::new();
        let mut k = x;
        while s.len() < len {
            k = k.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
            s.push_str(&format!("{{\"user\":{},\"op\":\"{}\",\"ms\":{}}}\n", (k >> 40) % 5000, ["get", "put", "scan", "del"][(k >> 20) as usize % 4], (k >> 50) % 900));
        }
        s.truncate(len);
        v.push(s.into_bytes());
    }
    v
}

fn replay_samples() {
    let manifest = std::fs::read_to_string("samples/manifest.txt").expect("samples/manifest.txt");
    println!("== stored samples (one-shot decode into a buffer of the recorded size)");
    for line in manifest.lines() {
        let f: Vec<&str> = line.split_whitespace().collect();
        let (file, algo, cap) = (f[0], f[1], f[2].parse::<usize>().unwrap());
        let data = std::fs::read(format!("samples/{file}")).unwrap();
        let mut out = vec![0u8; cap];
        let r = catch_unwind(AssertUnwindSafe(|| one_shot(algo, &data, &mut out)));
        let status = match r {
            Ok(Ok(n)) => format!("ok, {n} bytes"),
            Ok(Err(e)) => format!("error: {e}"),
            Err(_) => "PANICKED".to_string(),
        };
        println!("{:<28} {:>6} B in  -> {}", file, data.len(), status);
    }
}

fn throughput() {
    let recs = records();
    let total: usize = recs.iter().map(|r| r.len()).sum();
    println!("== {} records, {} bytes total ({} B average)", recs.len(), total, total / recs.len());
    for algo in ["chameleon", "cheetah", "lion"] {
        let enc: Vec<Vec<u8>> = recs.iter().map(|r| encode(algo, r)).collect();
        let mut out = vec![0u8; 8192];
        let reps = 20;
        let t0 = unsafe { clock() };
        for _ in 0..reps {
            for (e, r) in enc.iter().zip(&recs) {
                let n = one_shot(algo, e, &mut out[..r.len()]).unwrap();
                assert_eq!(&out[..n], &r[..]);
            }
        }
        let per_rec = (unsafe { clock() } - t0) as f64 / (reps * recs.len()) as f64;
        let bulk: Vec<u8> = recs.concat();
        let be = encode(algo, &bulk);
        let mut bo = vec![0u8; bulk.len()];
        let t0 = unsafe { clock() };
        for _ in 0..reps { one_shot(algo, &be, &mut bo).unwrap(); }
        let bulk_us = (unsafe { clock() } - t0) as f64 / reps as f64;
        println!("{:<10} one record at a time: {:7.2} us/record, {:7.1} MB/s cpu | same bytes as one buffer: {:7.1} MB/s cpu",
                 algo, per_rec, total as f64 / (per_rec * recs.len() as f64), total as f64 / bulk_us);
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() == 5 && args[1] == "--capi" {
        let data = std::fs::read(&args[2]).unwrap();
        let cap: usize = args[4].parse().unwrap();
        let mut out = vec![0u8; cap];
        let n = match args[3].as_str() {
            "chameleon" => Chameleon::chameleon_decode(data.as_ptr(), data.len(), out.as_mut_ptr(), cap),
            "cheetah" => Cheetah::cheetah_decode(data.as_ptr(), data.len(), out.as_mut_ptr(), cap),
            _ => Lion::lion_decode(data.as_ptr(), data.len(), out.as_mut_ptr(), cap),
        };
        println!("C entry point returned {n}");
        return;
    }
    replay_samples();
    throughput();
}
