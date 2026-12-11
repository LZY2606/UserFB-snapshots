//
// Copyright (c) 2023 Nathan Fiedler
//
//! Compare the streaming chunker against the in-memory chunker on the same
//! bytes and report how long each took.
//!
//! ```shell
//! cargo run --release --example stream_check -- test/fixtures/SekienAkashita.jpg
//! cargo run --release --example stream_check -- --avg 16384 --max 1048576
//! cat test/fixtures/SekienAkashita.jpg | cargo run --release --example stream_check -- -
//! ```
//!
//! Without an input argument, 32 MiB of pseudo-random bytes are generated.
//! `--gen N` writes N pseudo-random bytes to stdout instead (handy for piping).
//! `--read-size N` hands the streaming chunker at most N bytes per `read()`,
//! the way a socket or pipe often does.
use std::env;
use std::fs::File;
use std::io::{self, Read, Write};
use std::time::Instant;

struct Tee<R: Read> {
    inner: R,
    copy: Vec<u8>,
}

impl<R: Read> Read for Tee<R> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let n = self.inner.read(buf)?;
        self.copy.extend_from_slice(&buf[..n]);
        Ok(n)
    }
}

struct Limited<R: Read> {
    inner: R,
    limit: usize,
}

impl<R: Read> Read for Limited<R> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let n = buf.len().min(self.limit);
        self.inner.read(&mut buf[..n])
    }
}

type Row = (u64, usize, u64);

fn stream_rows<R: Read>(v2016: bool, src: R, min: usize, avg: usize, max: usize) -> Vec<Row> {
    let mut rows = Vec::new();
    if v2016 {
        for c in fastcdc::v2016::StreamCDC::new(src, min, avg, max) {
            let c = c.expect("stream error");
            rows.push((c.offset, c.length, c.hash));
        }
    } else {
        for c in fastcdc::v2020::StreamCDC::new(src, min, avg, max) {
            let c = c.expect("stream error");
            rows.push((c.offset, c.length, c.hash));
        }
    }
    rows
}

fn memory_rows(v2016: bool, data: &[u8], min: usize, avg: usize, max: usize) -> Vec<Row> {
    if v2016 {
        fastcdc::v2016::FastCDC::new(data, min, avg, max)
            .map(|c| (c.offset as u64, c.length, c.hash))
            .collect()
    } else {
        fastcdc::v2020::FastCDC::new(data, min, avg, max)
            .map(|c| (c.offset as u64, c.length, c.hash))
            .collect()
    }
}

fn generate(len: usize) -> Vec<u8> {
    let mut x: u64 = 0x9E37_79B9_7F4A_7C15;
    let mut out = Vec::with_capacity(len);
    while out.len() < len {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        out.extend_from_slice(&x.to_le_bytes());
    }
    out.truncate(len);
    out
}

fn main() {
    let mut avg = 16384usize;
    let mut min = 0usize;
    let mut max = 0usize;
    let mut v2016 = false;
    let mut limit = usize::MAX;
    let mut input: Option<String> = None;
    let mut args = env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--avg" => avg = args.next().unwrap().parse().unwrap(),
            "--min" => min = args.next().unwrap().parse().unwrap(),
            "--max" => max = args.next().unwrap().parse().unwrap(),
            "--v2016" => v2016 = true,
            "--read-size" => limit = args.next().unwrap().parse().unwrap(),
            "--gen" => {
                let n: usize = args.next().unwrap().parse().unwrap();
                io::stdout().lock().write_all(&generate(n)).expect("write");
                return;
            }
            _ => input = Some(a),
        }
    }
    if min == 0 {
        min = avg / 4;
    }
    if max == 0 {
        max = avg * 4;
    }
    let start = Instant::now();
    let (data, stream) = match input.as_deref() {
        Some("-") => {
            let mut tee = Tee { inner: Limited { inner: io::stdin().lock(), limit }, copy: Vec::new() };
            let rows = stream_rows(v2016, &mut tee, min, avg, max);
            (tee.copy, rows)
        }
        Some(path) => {
            let rows = stream_rows(v2016, Limited { inner: File::open(path).expect("open"), limit }, min, avg, max);
            (std::fs::read(path).expect("read"), rows)
        }
        None => {
            let data = generate(32 << 20);
            let rows = stream_rows(v2016, Limited { inner: io::Cursor::new(&data[..]), limit }, min, avg, max);
            (data, rows)
        }
    };
    let stream_secs = start.elapsed().as_secs_f64();
    let start = Instant::now();
    let memory = memory_rows(v2016, &data, min, avg, max);
    let memory_secs = start.elapsed().as_secs_f64();
    let mib = data.len() as f64 / (1 << 20) as f64;
    println!("bytes={} min={} avg={} max={} module={}", data.len(), min, avg, max,
        if v2016 { "v2016" } else { "v2020" });
    println!("in-memory chunks={} {:.1} MiB/s", memory.len(), mib / memory_secs);
    println!("streaming chunks={} {:.1} MiB/s", stream.len(), mib / stream_secs);
    match memory.iter().zip(stream.iter()).position(|(a, b)| a != b) {
        Some(i) => println!("first difference at chunk {}: memory={:?} stream={:?}", i, memory[i], stream[i]),
        None if memory.len() != stream.len() => println!("chunk counts differ"),
        None => println!("chunk boundaries match"),
    }
}
