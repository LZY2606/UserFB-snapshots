//! Replay a JSON document through `PartialJson` the way an LLM stream delivers it: in small
//! deltas of random size.
//!
//!     cargo run --release --example partial_stream -- [--chunks 1-16] [--seed N] [--mode trailing|on] FILE...
//!
//! For every file this prints the whole-buffer parse speed, the streamed speed, and how many
//! of the values returned along the way differ from parsing the same prefix in one piece.

use std::time::Instant;

use jiter::{JsonValue, PartialJson, PartialMode};

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn range(&mut self, lo: usize, hi: usize) -> usize {
        lo + (self.next() % (hi - lo + 1) as u64) as usize
    }
}

fn cuts(len: usize, lo: usize, hi: usize, seed: u64) -> Vec<usize> {
    let mut rng = Rng(seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1);
    let mut out = Vec::new();
    let mut at = 0;
    while at < len {
        at = (at + rng.range(lo, hi)).min(len);
        out.push(at);
    }
    out
}

type Outcome = Result<Option<JsonValue<'static>>, jiter::JsonError>;

fn expected(prefix: &[u8], mode: PartialMode) -> Outcome {
    match JsonValue::parse_with_config(prefix, false, mode) {
        Ok(v) => Ok(Some(v.into_static())),
        Err(e) if e.allowed_if_partial_public() => Ok(None),
        Err(e) => Err(e),
    }
}

trait AllowedIfPartial {
    fn allowed_if_partial_public(&self) -> bool;
}

impl AllowedIfPartial for jiter::JsonError {
    fn allowed_if_partial_public(&self) -> bool {
        use jiter::JsonErrorType::*;
        matches!(
            self.error_type,
            EofWhileParsingList
                | EofWhileParsingObject
                | EofWhileParsingString
                | EofWhileParsingValue
                | ExpectedListCommaOrEnd
                | ExpectedObjectCommaOrEnd
        )
    }
}

fn main() {
    let mut args = std::env::args().skip(1);
    let (mut lo, mut hi, mut seed, mut mode) = (1usize, 16usize, 1u64, PartialMode::TrailingStrings);
    let mut files = Vec::new();
    while let Some(a) = args.next() {
        match a.as_str() {
            "--chunks" => {
                let v = args.next().expect("--chunks LO-HI");
                let (a, b) = v.split_once('-').expect("--chunks LO-HI");
                lo = a.parse().unwrap();
                hi = b.parse().unwrap();
            }
            "--seed" => seed = args.next().expect("--seed N").parse().unwrap(),
            "--mode" => {
                mode = match args.next().as_deref() {
                    Some("on") => PartialMode::On,
                    Some("trailing") => PartialMode::TrailingStrings,
                    other => panic!("unknown mode {other:?}"),
                }
            }
            _ => files.push(a),
        }
    }
    if files.is_empty() {
        eprintln!("usage: partial_stream [--chunks LO-HI] [--seed N] [--mode trailing|on] FILE...");
        std::process::exit(2);
    }
    let mut bad_files = 0;
    for path in files {
        let data = std::fs::read(&path).unwrap();
        let mb = data.len() as f64 / 1e6;

        let reps = (20_000_000 / data.len().max(1)).clamp(3, 2000);
        let t = Instant::now();
        for _ in 0..reps {
            std::hint::black_box(JsonValue::parse_with_config(&data, false, mode).ok());
        }
        let whole = mb * reps as f64 / t.elapsed().as_secs_f64();

        let cut = cuts(data.len(), lo, hi, seed);
        let mut stream = PartialJson::new(mode);
        let t = Instant::now();
        let mut start = 0;
        for &end in &cut {
            let r = stream.feed(&data[start..end]);
            std::hint::black_box(r.is_ok());
            start = end;
        }
        let streamed = mb / t.elapsed().as_secs_f64();

        let mut stream = PartialJson::new(mode);
        let (mut bad, mut first) = (0usize, None);
        let mut start = 0;
        for &end in &cut {
            let got: Outcome = stream.feed(&data[start..end]).map(|v| v.cloned());
            if got != expected(&data[..end], mode) {
                bad += 1;
                first.get_or_insert(end);
            }
            start = end;
        }

        println!("{path}: {} bytes, chunks {lo}-{hi}, seed {seed}, {} feeds", data.len(), cut.len());
        println!("  whole buffer : {whole:9.1} MB/s");
        println!("  streamed     : {streamed:9.2} MB/s");
        match first {
            None => println!("  prefix check : all {} feeds match a one-piece parse of the same prefix", cut.len()),
            Some(at) => {
                bad_files += 1;
                println!("  prefix check : {bad} of {} feeds differ from a one-piece parse of the same prefix (first after byte {at})", cut.len());
            }
        }
    }
    std::process::exit(i32::from(bad_files > 0));
}
