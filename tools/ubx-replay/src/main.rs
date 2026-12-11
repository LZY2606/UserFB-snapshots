//! Replays a recorded receiver capture (UBX + RTCM3) through `ublox::Parser`
//! the way the base-station relay reads it: from a serial port / TCP socket
//! in reads of whatever size the OS hands back.
//!
//! Usage: cargo run --release -p ubx-replay -- [capture] [read sizes...]
//! Defaults: tools/ubx-replay/data/base-station.ubx, read sizes 1 7 512 4096 65536 262144

use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicUsize, Ordering};

struct Tracking;
static LIVE: AtomicUsize = AtomicUsize::new(0);
static HIGH: AtomicUsize = AtomicUsize::new(0);

unsafe impl GlobalAlloc for Tracking {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        let p = System.alloc(l);
        if !p.is_null() {
            let c = LIVE.fetch_add(l.size(), Ordering::Relaxed) + l.size();
            HIGH.fetch_max(c, Ordering::Relaxed);
        }
        p
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        System.dealloc(p, l);
        LIVE.fetch_sub(l.size(), Ordering::Relaxed);
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
        let q = System.realloc(p, l, n);
        if !q.is_null() {
            if n >= l.size() {
                let c = LIVE.fetch_add(n - l.size(), Ordering::Relaxed) + (n - l.size());
                HIGH.fetch_max(c, Ordering::Relaxed);
            } else {
                LIVE.fetch_sub(l.size() - n, Ordering::Relaxed);
            }
        }
        q
    }
}

#[global_allocator]
static GA: Tracking = Tracking;

#[derive(Default)]
struct Tally {
    ubx: usize,
    rtcm: usize,
    errors: usize,
    peak: usize,
}

fn replay(data: &[u8], read_size: usize) -> Tally {
    let mut t = Tally::default();
    let base = LIVE.load(Ordering::Relaxed);
    HIGH.store(base, Ordering::Relaxed);
    {
        let mut parser = ublox::Parser::<Vec<u8>, ublox::proto23::Proto23>::default();
        for chunk in data.chunks(read_size.max(1)) {
            let mut it = parser.consume_ubx_rtcm(chunk);
            while let Some(item) = it.next() {
                match item {
                    Ok(ublox::AnyPacketRef::Ubx(_)) => t.ubx += 1,
                    Ok(ublox::AnyPacketRef::Rtcm(_)) => t.rtcm += 1,
                    Ok(ublox::AnyPacketRef::Nmea(_)) => {},
                    Err(_) => t.errors += 1,
                }
            }
        }
    }
    t.peak = HIGH.load(Ordering::Relaxed) - base;
    t
}

fn main() {
    let mut args = std::env::args().skip(1);
    let path = args
        .next()
        .unwrap_or_else(|| concat!(env!("CARGO_MANIFEST_DIR"), "/data/base-station.ubx").to_string());
    let mut sizes: Vec<usize> = args.filter_map(|s| s.parse().ok()).collect();
    if sizes.is_empty() {
        sizes = vec![1, 7, 512, 4096, 65536, 262144];
    }
    let data = std::fs::read(&path).expect("read capture");
    println!("capture {} ({} bytes)", path, data.len());
    let whole = replay(&data, data.len());
    println!(
        "{:>10}  ubx={:<6} rtcm={:<6} errors={:<6} parser heap peak={} B",
        "one read", whole.ubx, whole.rtcm, whole.errors, whole.peak
    );
    for s in sizes {
        let t = replay(&data, s);
        println!(
            "{:>10}  ubx={:<6} rtcm={:<6} errors={:<6} parser heap peak={} B",
            format!("{s} B"),
            t.ubx,
            t.rtcm,
            t.errors,
            t.peak
        );
    }
}
