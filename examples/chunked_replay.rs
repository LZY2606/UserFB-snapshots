//! Replays XML documents through `Reader::read_event_into` the way they arrive
//! from a socket: every `read()` of the underlying stream returns a small random
//! number of bytes. The events (and reader positions) are compared with the
//! result of parsing the same document from one in-memory string, and heap
//! allocations made while reading are counted. Both readers use the same
//! configuration as the feed importer (`expand_empty_elements` enabled).
//!
//! Usage:
//!   cargo run --release --example chunked_replay -- [--rounds N] [--max-chunk N] [--seed N] FILE...

use std::alloc::{GlobalAlloc, Layout, System};
use std::io::{self, BufReader, Read};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};

use quick_xml::events::Event;
use quick_xml::reader::Reader;

struct Counting;

static COUNTING: AtomicBool = AtomicBool::new(false);
static ALLOCS: AtomicU64 = AtomicU64::new(0);

unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        if COUNTING.load(Ordering::Relaxed) {
            ALLOCS.fetch_add(1, Ordering::Relaxed);
        }
        unsafe { System.alloc(layout) }
    }
    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        unsafe { System.dealloc(ptr, layout) }
    }
    unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        if COUNTING.load(Ordering::Relaxed) {
            ALLOCS.fetch_add(1, Ordering::Relaxed);
        }
        unsafe { System.realloc(ptr, layout, new_size) }
    }
}

#[global_allocator]
static GLOBAL: Counting = Counting;

/// A stream that hands out between 1 and `max` bytes per `read()` call.
struct Trickle<'a> {
    data: &'a [u8],
    state: u64,
    max: usize,
}

impl Read for Trickle<'_> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if self.data.is_empty() {
            return Ok(0);
        }
        self.state ^= self.state << 13;
        self.state ^= self.state >> 7;
        self.state ^= self.state << 17;
        let want = 1 + (self.state % self.max as u64) as usize;
        let n = want.min(out.len()).min(self.data.len());
        out[..n].copy_from_slice(&self.data[..n]);
        self.data = &self.data[n..];
        Ok(n)
    }
}

fn describe(event: &Event) -> String {
    match event {
        Event::Start(e) => format!("Start({:?})", &**e),
        Event::End(e) => format!("End({:?})", &**e),
        Event::Empty(e) => format!("Empty({:?})", &**e),
        Event::Text(e) => format!("Text({:?})", &**e),
        Event::CData(e) => format!("CData({:?})", &**e),
        Event::Comment(e) => format!("Comment({:?})", &**e),
        Event::Decl(e) => format!("Decl({:?})", &**e),
        Event::PI(e) => format!("PI({:?})", &**e),
        Event::DocType(e) => format!("DocType({:?})", &**e),
        Event::GeneralRef(e) => format!("GeneralRef({:?})", &**e),
        Event::Eof => "Eof".to_string(),
    }
}

/// Parses the whole document from memory.
fn reference(xml: &str) -> Vec<String> {
    let mut reader = Reader::from_str(xml);
    reader.config_mut().expand_empty_elements = true;
    let mut out = Vec::new();
    loop {
        match reader.read_event() {
            Ok(Event::Eof) => break,
            Ok(e) => out.push(format!("{} @{}", describe(&e), reader.buffer_position())),
            Err(e) => {
                out.push(format!("Err({}) @{}", e, reader.error_position()));
                if !matches!(e, quick_xml::Error::IllFormed(_)) {
                    break;
                }
            }
        }
    }
    out
}

/// Parses the document as it arrives in small pieces. Returns the events and the
/// number of heap allocations made by the reading loop.
fn streamed(xml: &[u8], seed: u64, max_chunk: usize) -> (Vec<String>, u64) {
    let source = Trickle { data: xml, state: seed | 1, max: max_chunk };
    let mut reader = Reader::from_reader(BufReader::with_capacity(8 * 1024, source));
    reader.config_mut().expand_empty_elements = true;
    let mut out = Vec::with_capacity(4096);
    let mut buf = Vec::new();
    let mut allocs = 0;
    loop {
        ALLOCS.store(0, Ordering::Relaxed);
        COUNTING.store(true, Ordering::Relaxed);
        let result = reader.read_event_into(&mut buf);
        COUNTING.store(false, Ordering::Relaxed);
        allocs += ALLOCS.load(Ordering::Relaxed);
        match result {
            Ok(Event::Eof) => break,
            Ok(e) => out.push(format!("{} @{}", describe(&e), reader.buffer_position())),
            Err(e) => {
                out.push(format!("Err({}) @{}", e, reader.error_position()));
                if !matches!(e, quick_xml::Error::IllFormed(_)) {
                    break;
                }
            }
        }
        buf.clear();
    }
    (out, allocs)
}

fn main() {
    let mut rounds = 50u64;
    let mut max_chunk = 64usize;
    let mut seed = 1u64;
    let mut files = Vec::new();
    let mut args = std::env::args().skip(1);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--rounds" => rounds = args.next().and_then(|v| v.parse().ok()).expect("--rounds N"),
            "--max-chunk" => max_chunk = args.next().and_then(|v| v.parse().ok()).expect("--max-chunk N"),
            "--seed" => seed = args.next().and_then(|v| v.parse().ok()).expect("--seed N"),
            _ => files.push(arg),
        }
    }
    if files.is_empty() {
        eprintln!("usage: chunked_replay [--rounds N] [--max-chunk N] [--seed N] FILE...");
        std::process::exit(2);
    }

    let mut bad_total = 0;
    for file in &files {
        let xml = std::fs::read_to_string(file).expect("read input");
        let expected = reference(&xml);
        let (_, whole_allocs) = streamed(xml.as_bytes(), seed, usize::MAX >> 1);
        let mut bad = 0;
        let mut allocs = 0;
        let mut first: Option<(u64, usize, String, String)> = None;
        for r in 0..rounds {
            let s = seed.wrapping_mul(0x9E37_79B9_7F4A_7C15).wrapping_add(r);
            let (got, a) = streamed(xml.as_bytes(), s, max_chunk);
            allocs += a;
            if got != expected {
                bad += 1;
                if first.is_none() {
                    let i = got.iter().zip(&expected).take_while(|(a, b)| a == b).count();
                    let g = got.get(i).cloned().unwrap_or_else(|| "<missing>".into());
                    let e = expected.get(i).cloned().unwrap_or_else(|| "<missing>".into());
                    first = Some((r, i, e, g));
                }
            }
        }
        bad_total += bad;
        let bytes = (xml.len() as u64 * rounds) as f64;
        println!("{file}: {} bytes, {} events", xml.len(), expected.len());
        println!("  whole buffer : {:.5} allocs/byte", whole_allocs as f64 / xml.len() as f64);
        println!("  1..{max_chunk} bytes  : {:.5} allocs/byte over {rounds} rounds", allocs as f64 / bytes);
        println!("  mismatching rounds: {bad}/{rounds}");
        if let Some((r, i, e, g)) = first {
            println!("  first mismatch (round {r}, event #{i}):");
            println!("    expected {e}");
            println!("    got      {g}");
        }
    }
    if bad_total > 0 {
        std::process::exit(1);
    }
}
