//! Feed a pcap-ng capture through `PcapNGReader` the way a live source delivers it
//! (short reads of arbitrary size) and compare the blocks with a whole-buffer parse.
//!
//! ```text
//! cargo run --release --example pcapng-stream-check -- [FILE] [--gen SEED] [--size-mb N]
//!     [--chunks PLAN[,PLAN...]] [--capacity BYTES] [--small] [--count-only]
//! ```
//!
//! PLAN is `whole` (one read for everything the buffer can take), `fixed:N` (every read
//! returns at most N bytes), `rand:SEED:MAX` (reads of 1..=MAX bytes, pseudo-random) or
//! `socket` (the capture is written into a local Unix socket and read back from it).
//! Without FILE a synthetic multi-section capture is generated (`--gen`, default 1;
//! `--small` keeps every packet under 100 bytes). `--count-only` skips decoding the
//! block fields and only checks the number of blocks, to time the reader itself.

use pcap_parser::pcapng::*;
use pcap_parser::traits::PcapReaderIterator;
use pcap_parser::*;
use std::io::Read;
use std::time::Instant;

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

fn put32(v: &mut Vec<u8>, x: u32, be: bool) {
    v.extend_from_slice(&if be { x.to_be_bytes() } else { x.to_le_bytes() });
}
fn put16(v: &mut Vec<u8>, x: u16, be: bool) {
    v.extend_from_slice(&if be { x.to_be_bytes() } else { x.to_le_bytes() });
}
fn pad4(v: &mut Vec<u8>) {
    while v.len() % 4 != 0 {
        v.push(0);
    }
}
fn opt(body: &mut Vec<u8>, code: u16, val: &[u8], be: bool) {
    put16(body, code, be);
    put16(body, val.len() as u16, be);
    body.extend_from_slice(val);
    pad4(body);
}
fn end_opts(body: &mut Vec<u8>, be: bool) {
    put16(body, 0, be);
    put16(body, 0, be);
}
fn block(out: &mut Vec<u8>, ty: u32, body: &[u8], be: bool) {
    let len = 12 + body.len() as u32;
    put32(out, ty, be);
    put32(out, len, be);
    out.extend_from_slice(body);
    put32(out, len, be);
}

/// Synthetic capture: several sections with alternating byte order, a few interfaces
/// each, and a mix of packet, name-resolution and statistics blocks.
fn generate(seed: u64, size: usize, small: bool) -> Vec<u8> {
    let mut r = Rng(seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1);
    let mut out = Vec::with_capacity(size + 4096);
    let mut be = false;
    while out.len() < size {
        let mut b = Vec::new();
        put32(&mut b, BOM_MAGIC, be);
        put16(&mut b, 1, be);
        put16(&mut b, 0, be);
        b.extend_from_slice(&(-1i64).to_le_bytes());
        if r.below(2) == 0 {
            opt(&mut b, 3, b"pcapng-stream-check", be);
            end_opts(&mut b, be);
        }
        block(&mut out, SHB_MAGIC, &b, be);
        let n_if = 1 + r.below(3) as u32;
        for i in 0..n_if {
            let mut b = Vec::new();
            put16(&mut b, [1u16, 101, 113][i as usize % 3], be);
            put16(&mut b, 0, be);
            put32(&mut b, 65535, be);
            if r.below(2) == 0 {
                opt(&mut b, 2, format!("eth{i}").as_bytes(), be);
                opt(&mut b, 9, &[6], be);
                end_opts(&mut b, be);
            }
            block(&mut out, IDB_MAGIC, &b, be);
        }
        let n_blocks = 20 + r.below(400);
        for _ in 0..n_blocks {
            let kind = r.below(100);
            let caplen = match r.below(10) {
                _ if small => 40 + r.below(60),
                0..=5 => 42 + r.below(200),
                6..=8 => 200 + r.below(1300),
                _ => 1500 + r.below(9000),
            } as usize;
            let payload: Vec<u8> = (0..caplen).map(|_| r.next() as u8).collect();
            let mut b = Vec::new();
            if kind < 85 {
                put32(&mut b, r.below(n_if as u64) as u32, be);
                put32(&mut b, (r.next() >> 40) as u32, be);
                put32(&mut b, r.next() as u32, be);
                put32(&mut b, caplen as u32, be);
                put32(&mut b, caplen as u32 + r.below(4) as u32, be);
                b.extend_from_slice(&payload);
                pad4(&mut b);
                if r.below(4) == 0 {
                    opt(&mut b, 1, b"retransmission", be);
                    end_opts(&mut b, be);
                }
                block(&mut out, EPB_MAGIC, &b, be);
            } else if kind < 92 {
                put32(&mut b, caplen as u32, be);
                b.extend_from_slice(&payload);
                pad4(&mut b);
                block(&mut out, SPB_MAGIC, &b, be);
            } else if kind < 96 {
                put16(&mut b, 1, be);
                put16(&mut b, 14, be);
                b.extend_from_slice(&[10, 0, 0, r.below(255) as u8]);
                b.extend_from_slice(b"host.local\0");
                pad4(&mut b);
                put16(&mut b, 0, be);
                put16(&mut b, 0, be);
                block(&mut out, NRB_MAGIC, &b, be);
            } else {
                put32(&mut b, r.below(n_if as u64) as u32, be);
                put32(&mut b, 1, be);
                put32(&mut b, 2, be);
                let mut v = Vec::new();
                put32(&mut v, r.next() as u32, be);
                put32(&mut v, 0, be);
                opt(&mut b, 4, &v, be);
                end_opts(&mut b, be);
                block(&mut out, ISB_MAGIC, &b, be);
            }
        }
        if r.below(3) != 0 {
            be = !be;
        }
    }
    out
}

/// One line per block: type, length on the wire, a few decoded fields and a hash of
/// the raw block bytes.
fn describe(b: &PcapBlockOwned, raw: &[u8]) -> String {
    finish(fields(b), raw)
}

fn finish(fields: String, raw: &[u8]) -> String {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for &x in raw {
        h = (h ^ x as u64).wrapping_mul(0x100_0000_01b3);
    }
    format!("{} len={} h={:016x}", fields, raw.len(), h)
}

fn fields(b: &PcapBlockOwned) -> String {
    match b {
        PcapBlockOwned::NG(Block::SectionHeader(s)) => format!("shb be={}", s.big_endian()),
        PcapBlockOwned::NG(Block::InterfaceDescription(i)) => {
            format!("idb lt={} snap={}", i.linktype.0, i.snaplen)
        }
        PcapBlockOwned::NG(Block::EnhancedPacket(e)) => format!(
            "epb if={} ts={}:{} cap={} orig={}",
            e.if_id, e.ts_high, e.ts_low, e.caplen, e.origlen
        ),
        PcapBlockOwned::NG(Block::SimplePacket(s)) => format!("spb orig={}", s.origlen),
        PcapBlockOwned::NG(b) => format!("magic={:08x}", b.magic()),
        _ => "legacy".to_string(),
    }
}

fn reference(data: &[u8]) -> Vec<String> {
    let mut out = Vec::new();
    let mut rem = data;
    let mut be = false;
    while !rem.is_empty() {
        let res = if be { parse_block_be(rem) } else { parse_block_le(rem) };
        match res {
            Ok((r, b)) => {
                let used = rem.len() - r.len();
                if let Block::SectionHeader(ref s) = b {
                    be = s.big_endian();
                }
                out.push(describe(&PcapBlockOwned::from(b), &rem[..used]));
                rem = r;
            }
            Err(e) => {
                out.push(format!("error {e:?}"));
                break;
            }
        }
    }
    out
}

enum Plan {
    Socket,
    Whole,
    Fixed(usize),
    Rand(u64, usize),
}

struct ChunkReader<'a> {
    data: &'a [u8],
    plan: &'a Plan,
    rng: Rng,
}

impl Read for ChunkReader<'_> {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        let max = match *self.plan {
            Plan::Whole | Plan::Socket => buf.len(),
            Plan::Fixed(n) => n,
            Plan::Rand(_, m) => 1 + self.rng.below(m as u64) as usize,
        };
        let n = max.min(buf.len()).min(self.data.len());
        buf[..n].copy_from_slice(&self.data[..n]);
        self.data = &self.data[n..];
        Ok(n)
    }
}

fn stream(data: &[u8], plan: &Plan, capacity: usize, count_only: bool) -> Result<Vec<String>, String> {
    if let Plan::Socket = plan {
        let (mut tx, rx) = std::os::unix::net::UnixStream::pair().map_err(|e| e.to_string())?;
        let owned = data.to_vec();
        let writer = std::thread::spawn(move || {
            use std::io::Write;
            for c in owned.chunks(65536) {
                if tx.write_all(c).is_err() {
                    break;
                }
            }
        });
        let res = stream_from(rx, capacity, count_only);
        let _ = writer.join();
        return res;
    }
    let seed = match *plan {
        Plan::Rand(s, _) => s,
        _ => 1,
    };
    let src = ChunkReader { data, plan, rng: Rng(seed.wrapping_mul(0x2545_F491_4F6C_DD1D) | 1) };
    stream_from(src, capacity, count_only)
}

fn stream_from<R: Read>(src: R, capacity: usize, count_only: bool) -> Result<Vec<String>, String> {
    let mut reader = PcapNGReader::new(capacity, src).map_err(|e| format!("open: {e:?}"))?;
    let mut out = Vec::new();
    let mut idle = 0;
    loop {
        match reader.next() {
            Ok((offset, block)) => {
                idle = 0;
                if count_only {
                    drop(block);
                    out.push(String::new());
                } else {
                    let f = fields(&block);
                    out.push(finish(f, &reader.data()[..offset]));
                }
                reader.consume(offset);
            }
            Err(PcapError::Eof) => break,
            Err(PcapError::Incomplete(_)) => {
                idle += 1;
                if idle > 1_000_000 {
                    out.push("error: no progress".to_string());
                    break;
                }
                reader.refill().map_err(|e| format!("refill: {e:?}"))?;
            }
            Err(e) => {
                out.push(format!("error {e:?}"));
                break;
            }
        }
    }
    Ok(out)
}

fn parse_plan(s: &str) -> Plan {
    let p: Vec<&str> = s.split(':').collect();
    match p[0] {
        "whole" => Plan::Whole,
        "socket" => Plan::Socket,
        "fixed" => Plan::Fixed(p[1].parse().expect("fixed:N")),
        "rand" => Plan::Rand(p[1].parse().expect("rand:SEED:MAX"), p[2].parse().expect("rand:SEED:MAX")),
        _ => panic!("unknown chunk plan {}", s),
    }
}

fn main() {
    let mut file = None;
    let mut gen = 1u64;
    let mut size_mb = 8usize;
    let mut small = false;
    let mut count_only = false;
    let mut capacity = 65536usize;
    let mut plans = "whole,socket,fixed:1,fixed:7,fixed:1460,rand:1:4096,rand:2:65536".to_string();
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--gen" => gen = args.next().unwrap().parse().unwrap(),
            "--size-mb" => size_mb = args.next().unwrap().parse().unwrap(),
            "--capacity" => capacity = args.next().unwrap().parse().unwrap(),
            "--chunks" => plans = args.next().unwrap(),
            "--small" => small = true,
            "--count-only" => count_only = true,
            _ => file = Some(a),
        }
    }
    let data = match file {
        Some(f) => std::fs::read(&f).expect("read input"),
        None => generate(gen, size_mb << 20, small),
    };
    let expected = reference(&data);
    println!("input: {} bytes, {} blocks (whole-buffer parse)", data.len(), expected.len());
    let mut bad = 0;
    for p in plans.split(',') {
        let plan = parse_plan(p);
        let t = Instant::now();
        let got = stream(&data, &plan, capacity, count_only);
        let secs = t.elapsed().as_secs_f64();
        match got {
            Err(e) => {
                bad += 1;
                println!("{p:>14}: FAILED {e}");
            }
            Ok(got) => {
                let first = if count_only {
                    None
                } else {
                    expected.iter().zip(got.iter()).position(|(a, b)| a != b)
                };
                let ok = first.is_none() && expected.len() == got.len();
                if !ok {
                    bad += 1;
                }
                let mbps = data.len() as f64 / secs / 1e6;
                print!("{p:>14}: {} blocks, {:8.1} MB/s, {}", got.len(), mbps, if ok { "ok" } else { "MISMATCH" });
                if let Some(i) = first {
                    print!(" at block #{i}: expected `{}` got `{}`", expected[i], got[i]);
                } else if !ok {
                    print!(" (expected {} blocks)", expected.len());
                }
                println!();
            }
        }
    }
    std::process::exit(if bad == 0 { 0 } else { 1 });
}
