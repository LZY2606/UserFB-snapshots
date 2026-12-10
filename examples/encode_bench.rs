//! Encode files with the GPT-2 vocabulary shipped in `assets/` and report
//! throughput. Usage:
//!
//!     cargo run --release --example encode_bench -- FILE...
//!
//! Prints one line per file plus a token checksum, so runs can be compared.

use std::collections::HashSet;
use std::time::Instant;

use tiktoken::{CoreBPE, Rank};

const GPT2_PATTERN: &str =
    r"'(?:[sdmt]|ll|ve|re)| ?\p{L}+| ?\p{N}+| ?[^\s\p{L}\p{N}]+|\s+(?!\S)|\s+";

fn b64_decode(s: &str) -> Vec<u8> {
    fn val(c: u8) -> u32 {
        match c {
            b'A'..=b'Z' => (c - b'A') as u32,
            b'a'..=b'z' => (c - b'a' + 26) as u32,
            b'0'..=b'9' => (c - b'0' + 52) as u32,
            b'+' => 62,
            b'/' => 63,
            _ => panic!("bad base64 byte {c}"),
        }
    }
    let bytes: Vec<u8> = s.bytes().filter(|&c| c != b'=').collect();
    let mut out = Vec::with_capacity(bytes.len() * 3 / 4);
    for chunk in bytes.chunks(4) {
        let mut acc = 0u32;
        for (i, &c) in chunk.iter().enumerate() {
            acc |= val(c) << (18 - 6 * i);
        }
        let n = chunk.len() * 6 / 8;
        for i in 0..n {
            out.push((acc >> (16 - 8 * i)) as u8);
        }
    }
    out
}

pub fn load_gpt2(path: &str) -> CoreBPE {
    let text = std::fs::read_to_string(path).expect("read vocab");
    let mut encoder: Vec<(Vec<u8>, Rank)> = Vec::new();
    for line in text.lines().filter(|l| !l.is_empty()) {
        let (tok, rank) = line.split_once(' ').expect("vocab line");
        encoder.push((b64_decode(tok), rank.parse().expect("rank")));
    }
    let n = encoder.len() as Rank;
    let special = vec![("<|endoftext|>".to_string(), n)];
    CoreBPE::new::<_, _, std::iter::Empty<(String, (Rank, Rank))>>(encoder, special, GPT2_PATTERN)
        .expect("build CoreBPE")
}

fn fnv(tokens: &[Rank]) -> u64 {
    let mut h: u64 = 0xcbf29ce484222325;
    for &t in tokens {
        for b in t.to_le_bytes() {
            h ^= b as u64;
            h = h.wrapping_mul(0x100000001b3);
        }
    }
    h
}

fn main() {
    let vocab = std::env::var("BPE_VOCAB").unwrap_or_else(|_| {
        concat!(env!("CARGO_MANIFEST_DIR"), "/assets/gpt2.tiktoken").to_string()
    });
    let bpe = load_gpt2(&vocab);
    let files: Vec<String> = std::env::args().skip(1).collect();
    if files.is_empty() {
        eprintln!("usage: encode_bench FILE...");
        std::process::exit(2);
    }
    let allowed: HashSet<&str> = HashSet::new();
    let mut total_bytes = 0usize;
    let mut total_secs = 0f64;
    for f in &files {
        let text = std::fs::read_to_string(f).expect("read input");
        let t0 = Instant::now();
        let (tokens, _) = bpe.encode(&text, &allowed).expect("encode");
        let dt = t0.elapsed().as_secs_f64();
        total_bytes += text.len();
        total_secs += dt;
        println!(
            "{:<40} {:>10} bytes {:>9} tokens {:>9.1} ms {:>8.2} MB/s  fnv={:016x}",
            f,
            text.len(),
            tokens.len(),
            dt * 1e3,
            text.len() as f64 / dt / 1e6,
            fnv(&tokens)
        );
    }
    println!(
        "total {:>10} bytes {:>9.1} ms {:>8.2} MB/s",
        total_bytes,
        total_secs * 1e3,
        total_bytes as f64 / total_secs / 1e6
    );
}
