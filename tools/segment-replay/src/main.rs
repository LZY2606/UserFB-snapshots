//! Replays a synthetic binary Ion journal (fixed-size, preallocated segments) through the
//! streaming reader the way our ingestion service receives it: an `io::Read` that hands back
//! whatever the socket had, from a single byte up to a few KiB at a time.
//!
//! For every read pattern it reports how many top-level values differ from reading the same
//! bytes as one slice, and finally the peak heap used while streaming the journal.
//!
//! Usage: cargo run --release --manifest-path tools/segment-replay/Cargo.toml [-- <journal.10n>]
//! With a path, that file is replayed instead of the generated journal.

use ion_rs::{Element, IonResult};
use std::alloc::{GlobalAlloc, Layout, System};
use std::io::{self, Read};
use std::sync::atomic::{AtomicUsize, Ordering::Relaxed};

struct CountingAlloc;
static CURRENT: AtomicUsize = AtomicUsize::new(0);
static PEAK: AtomicUsize = AtomicUsize::new(0);

unsafe impl GlobalAlloc for CountingAlloc {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let p = System.alloc(layout);
        if !p.is_null() {
            let now = CURRENT.fetch_add(layout.size(), Relaxed) + layout.size();
            PEAK.fetch_max(now, Relaxed);
        }
        p
    }
    unsafe fn dealloc(&self, p: *mut u8, layout: Layout) {
        System.dealloc(p, layout);
        CURRENT.fetch_sub(layout.size(), Relaxed);
    }
    unsafe fn realloc(&self, p: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        let q = System.realloc(p, layout, new_size);
        if !q.is_null() {
            if new_size > layout.size() {
                let now = CURRENT.fetch_add(new_size - layout.size(), Relaxed) + new_size - layout.size();
                PEAK.fetch_max(now, Relaxed);
            } else {
                CURRENT.fetch_sub(layout.size() - new_size, Relaxed);
            }
        }
        q
    }
}

#[global_allocator]
static GLOBAL: CountingAlloc = CountingAlloc;

/// Hands out the journal in pieces of `1..=max` bytes (or exactly `max` when `fixed`).
struct Socket<'a> {
    data: &'a [u8],
    pos: usize,
    max: usize,
    fixed: bool,
    rng: u64,
}

impl Read for Socket<'_> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let mut n = self.max;
        if !self.fixed {
            self.rng ^= self.rng << 13;
            self.rng ^= self.rng >> 7;
            self.rng ^= self.rng << 17;
            n = 1 + (self.rng as usize % self.max);
        }
        let n = n.min(buf.len()).min(self.data.len() - self.pos);
        buf[..n].copy_from_slice(&self.data[self.pos..self.pos + n]);
        self.pos += n;
        Ok(n)
    }
}

// ---- a tiny hand-rolled Ion 1.0 binary encoder, enough to lay out journal segments ----

fn var_uint(mut n: usize) -> Vec<u8> {
    let mut out = vec![(n & 0x7f) as u8 | 0x80];
    n >>= 7;
    while n > 0 {
        out.push((n & 0x7f) as u8);
        n >>= 7;
    }
    out.reverse();
    out
}

fn typed(type_code: u8, body: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(body.len() + 4);
    if body.len() < 14 {
        out.push(type_code << 4 | body.len() as u8);
    } else {
        out.push(type_code << 4 | 14);
        out.extend(var_uint(body.len()));
    }
    out.extend_from_slice(body);
    out
}

fn uint(n: u64) -> Vec<u8> {
    let bytes = n.to_be_bytes();
    let skip = bytes.iter().take_while(|b| **b == 0).count();
    bytes[skip..].to_vec()
}

fn int(n: i64) -> Vec<u8> {
    typed(if n >= 0 { 2 } else { 3 }, &uint(n.unsigned_abs()))
}
fn string(s: &str) -> Vec<u8> {
    typed(8, s.as_bytes())
}
fn symbol(sid: usize) -> Vec<u8> {
    typed(7, &uint(sid as u64))
}
fn blob(b: &[u8]) -> Vec<u8> {
    typed(10, b)
}
fn list(items: &[Vec<u8>]) -> Vec<u8> {
    typed(11, &items.concat())
}
fn structure(fields: &[(usize, Vec<u8>)]) -> Vec<u8> {
    let mut body = vec![];
    for (sid, v) in fields {
        body.extend(var_uint(*sid));
        body.extend_from_slice(v);
    }
    typed(13, &body)
}
fn annotated(sids: &[usize], value: Vec<u8>) -> Vec<u8> {
    let seq: Vec<u8> = sids.iter().flat_map(|s| var_uint(*s)).collect();
    let mut body = var_uint(seq.len());
    body.extend(seq);
    body.extend(value);
    typed(14, &body)
}
/// NOP padding occupying exactly `total` bytes (header included).
fn nop_pad(total: usize) -> Vec<u8> {
    if total <= 14 {
        let mut out = vec![(total - 1) as u8];
        out.resize(total, 0);
        return out;
    }
    for header in 2..8 {
        let body = total - header;
        if body >= 14 && var_uint(body).len() == header - 1 {
            let mut out = vec![0x0e];
            out.extend(var_uint(body));
            out.resize(total, 0);
            return out;
        }
    }
    // No single pad has exactly this size; split off a one-byte pad.
    let mut out = vec![0x00];
    out.extend(nop_pad(total - 1));
    out
}

const IVM: [u8; 4] = [0xe0, 0x01, 0x00, 0xea];
const SEGMENT: usize = 6 << 20;

/// Field names used by journal records; local symbol IDs start at 10.
const NAMES: [&str; 8] = ["id", "name", "tags", "payload", "event", "snapshot", "v2", "shard"];

fn symbol_table(symbols: &[String], append: bool) -> Vec<u8> {
    let mut fields = vec![];
    if append {
        fields.push((6, symbol(3))); // imports: $ion_symbol_table
    }
    fields.push((7, list(&symbols.iter().map(|s| string(s)).collect::<Vec<_>>())));
    annotated(&[3], structure(&fields))
}

fn journal() -> (Vec<u8>, usize, usize) {
    let mut rng: u64 = 0x2545_f491_4f6c_dd1d;
    let mut next = move |m: u64| {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        rng % m
    };
    let mut out = vec![];
    let mut records = 0;
    let mut largest = 0;
    for seg in 0..3 {
        let start = out.len();
        out.extend(IVM);
        out.extend(symbol_table(&NAMES.map(String::from), false));
        let mut extra = 18; // next local symbol ID
        while out.len() - start < SEGMENT / 3 {
            let r = next(100);
            let rec = if r < 6 {
                // A record that was retracted in place: its bytes were overwritten with padding.
                nop_pad(1 + next(300) as usize)
            } else if r < 8 {
                let syms: Vec<String> = (0..4).map(|i| format!("shard-{seg}-{extra}-{i}")).collect();
                extra += syms.len();
                symbol_table(&syms, true)
            } else if r < 10 {
                let body: Vec<u8> = (0..(64 << 10) + next(64 << 10)).map(|i| (i * 31 % 251) as u8).collect();
                annotated(&[15, 16], structure(&[(10, int(records as i64)), (13, blob(&body))]))
            } else {
                let tag = if extra > 18 { 18 + next((extra - 18) as u64) as usize } else { 17 };
                annotated(
                    &[14],
                    structure(&[
                        (10, int(records as i64)),
                        (11, string(&format!("rec-{records}-{}", "x".repeat(next(40) as usize)))),
                        (12, list(&[symbol(tag), int(next(1 << 20) as i64 - (1 << 19))])),
                    ]),
                )
            };
            if r >= 6 {
                largest = largest.max(rec.len());
                records += 1;
            }
            out.extend(rec);
        }
        // The rest of the segment is preallocated and stays padded until it is reused.
        let used = out.len() - start;
        out.extend(nop_pad(SEGMENT - used));
    }
    (out, records, largest)
}

fn read_all<R: Read + 'static>(input: R) -> (Vec<String>, Option<String>) {
    let mut values = vec![];
    let source: Box<dyn Read> = Box::new(input);
    let elements = match Element::iter(source) {
        Ok(it) => it,
        Err(e) => return (values, Some(e.to_string())),
    };
    for item in elements {
        match item {
            Ok(e) => values.push(e.to_string()),
            Err(e) => return (values, Some(e.to_string())),
        }
    }
    (values, None)
}

fn short(s: &str) -> String {
    if s.len() <= 90 {
        s.to_string()
    } else {
        format!("{}...", &s[..s.char_indices().take_while(|(i, _)| *i < 90).last().map_or(0, |(i, c)| i + c.len_utf8())])
    }
}

fn main() -> IonResult<()> {
    let (data, records, largest) = match std::env::args().nth(1) {
        Some(path) => {
            let data = std::fs::read(path)?;
            (data, 0, 0)
        }
        None => journal(),
    };
    let data: &'static [u8] = Box::leak(data.into_boxed_slice());
    if records > 0 {
        println!(
            "journal: {} bytes in 3 segments, {} records, largest record {} bytes",
            data.len(),
            records,
            largest
        );
    }

    let (reference, reference_err) = {
        let mut values = vec![];
        let mut err = None;
        for item in Element::iter(data)? {
            match item {
                Ok(e) => values.push(e.to_string()),
                Err(e) => {
                    err = Some(e.to_string());
                    break;
                }
            }
        }
        (values, err)
    };
    println!(
        "whole-buffer read: {} values{}",
        reference.len(),
        reference_err.as_deref().map(|e| format!(", then error: {e}")).unwrap_or_default()
    );

    let patterns: [(usize, bool); 5] = [(4096, true), (1500, true), (61, true), (512, false), (8, false)];
    for (max, fixed) in patterns {
        let socket = Socket { data, pos: 0, max, fixed, rng: 0x9e37_79b9_7f4a_7c15 ^ max as u64 };
        let (values, err) = read_all(socket);
        let differ = values.iter().zip(&reference).filter(|(a, b)| a != b).count()
            + values.len().abs_diff(reference.len());
        let label = if fixed { format!("{max}-byte reads") } else { format!("1..={max}-byte reads") };
        print!("{label}: {} values, {differ} differ from the whole-buffer read", values.len());
        if let Some(i) = values.iter().zip(&reference).position(|(a, b)| a != b) {
            print!(" (first at #{i}: got {} / expected {})", short(&values[i]), short(&reference[i]));
        }
        if err != reference_err {
            print!("; error: {}", err.as_deref().unwrap_or("none"));
        }
        println!();
    }

    let (count, peak) = stream_peak_heap(data);
    println!(
        "peak heap while streaming the journal (4096-byte reads, {count} values): {:.1} MiB",
        peak as f64 / (1 << 20) as f64
    );

    // A freshly preallocated segment that nothing has been written to yet.
    let mut fresh = IVM.to_vec();
    fresh.extend(nop_pad(SEGMENT - IVM.len()));
    let fresh: &'static [u8] = Box::leak(fresh.into_boxed_slice());
    let (count, peak) = stream_peak_heap(fresh);
    println!(
        "peak heap while streaming an empty {} MiB segment (4096-byte reads, {count} values): {:.1} MiB",
        SEGMENT >> 20,
        peak as f64 / (1 << 20) as f64
    );
    Ok(())
}

fn stream_peak_heap(data: &'static [u8]) -> (usize, usize) {
    let before = CURRENT.load(Relaxed);
    PEAK.store(before, Relaxed);
    let socket = Socket { data, pos: 0, max: 4096, fixed: true, rng: 0 };
    let source: Box<dyn Read> = Box::new(socket);
    let mut count = 0usize;
    for item in Element::iter(source).expect("reader") {
        if item.is_err() {
            break;
        }
        count += 1;
    }
    (count, PEAK.load(Relaxed) - before)
}
