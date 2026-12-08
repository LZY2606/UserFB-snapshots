//! Replay a JSON file through `PushJsonFeeder` the way it arrives from the
//! network (small chunks of random size) and compare the result with parsing
//! the same bytes in one piece.
//!
//! ```text
//! cargo run --release --example stream_replay -- examples/data/embeddings.json
//! cargo run --release --example stream_replay -- examples/data/highprec.json --chunks 64-512
//! ```

use actson::feeder::{JsonFeeder, PushJsonFeeder, SliceJsonFeeder};
use actson::{JsonEvent, JsonParser};
use std::time::Instant;

#[derive(Debug, PartialEq)]
enum Item {
    Event(JsonEvent, usize, Option<String>),
    Error(String, usize),
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
}

/// Record every event together with the value text and the number of bytes
/// parsed so far. `refill` is called whenever the parser needs more input.
fn record<T: JsonFeeder>(parser: &mut JsonParser<T>, mut refill: impl FnMut(&mut T)) -> Vec<Item> {
    let mut out = Vec::new();
    loop {
        match parser.next_event() {
            Ok(Some(JsonEvent::NeedMoreInput)) => refill(&mut parser.feeder),
            Ok(Some(e)) => {
                let value = match e {
                    JsonEvent::FieldName
                    | JsonEvent::ValueString
                    | JsonEvent::ValueInt
                    | JsonEvent::ValueFloat => Some(parser.current_str().unwrap().to_string()),
                    _ => None,
                };
                out.push(Item::Event(e, parser.parsed_bytes(), value));
            }
            Ok(None) => return out,
            Err(e) => {
                out.push(Item::Error(e.to_string(), parser.parsed_bytes()));
                return out;
            }
        }
    }
}

/// Parse `json` in one piece
fn replay_whole(json: &[u8]) -> Vec<Item> {
    record(&mut JsonParser::new(SliceJsonFeeder::new(json)), |_| {})
}

/// Feed `json` through a `PushJsonFeeder` in chunks whose size is chosen by
/// `chunk`
fn replay(json: &[u8], mut chunk: impl FnMut() -> usize) -> Vec<Item> {
    let mut i = 0;
    record(&mut JsonParser::new(PushJsonFeeder::new()), |feeder| {
        let end = (i + chunk()).min(json.len());
        i += feeder.push_bytes(&json[i..end]);
        if i == json.len() {
            feeder.done();
        }
    })
}

fn main() {
    let mut args = std::env::args().skip(1);
    let path = args.next().expect("usage: stream_replay <file.json> [--chunks MIN-MAX] [--seed N]");
    let (mut lo, mut hi, mut seed) = (1usize, 16usize, 1u64);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--chunks" => {
                let v = args.next().unwrap();
                let (a, b) = v.split_once('-').unwrap();
                lo = a.parse().unwrap();
                hi = b.parse().unwrap();
            }
            "--seed" => seed = args.next().unwrap().parse().unwrap(),
            _ => panic!("unknown argument {a}"),
        }
    }
    let json = std::fs::read(&path).unwrap();
    let mb = json.len() as f64 / 1e6;
    println!("file: {path} ({} bytes)", json.len());

    let t = Instant::now();
    let whole = replay_whole(&json);
    let whole_time = t.elapsed().as_secs_f64();
    println!("whole   : {} events, {:.1} MB/s", whole.len(), mb / whole_time);

    let mut rng = Rng(seed.wrapping_mul(0x9E3779B97F4A7C15) | 1);
    let t = Instant::now();
    let chunked = replay(&json, || lo + (rng.next() % (hi - lo + 1) as u64) as usize);
    let chunked_time = t.elapsed().as_secs_f64();
    println!("chunks {lo}-{hi} (seed {seed}): {} events, {:.1} MB/s", chunked.len(), mb / chunked_time);

    match whole.iter().zip(&chunked).position(|(a, b)| a != b) {
        None if whole.len() == chunked.len() => println!("events: identical"),
        pos => {
            let k = pos.unwrap_or(whole.len().min(chunked.len()));
            println!("events: MISMATCH at #{k}");
            println!("  whole  : {:?}", whole.get(k));
            println!("  chunked: {:?}", chunked.get(k));
            std::process::exit(1);
        }
    }
}
