// Decodes every FLAC file given on the command line (or every .flac file in a
// directory) and prints one line per file: outcome, decoded samples, and the
// heap usage observed while decoding it.

extern crate claxon;

use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::path::{Path, PathBuf};

struct Tracking;
static CURRENT: AtomicUsize = AtomicUsize::new(0);
static PEAK: AtomicUsize = AtomicUsize::new(0);

fn note_alloc(n: usize) {
    let now = CURRENT.fetch_add(n, Ordering::SeqCst) + n;
    PEAK.fetch_max(now, Ordering::SeqCst);
}

unsafe impl GlobalAlloc for Tracking {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        let p = System.alloc(l);
        if !p.is_null() { note_alloc(l.size()); }
        p
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        System.dealloc(p, l);
        CURRENT.fetch_sub(l.size(), Ordering::SeqCst);
    }
}

#[global_allocator]
static GLOBAL: Tracking = Tracking;

fn decode(path: &Path) -> Result<(u64, u32, u32), claxon::Error> {
    let mut reader = claxon::FlacReader::open(path)?;
    let info = reader.streaminfo();
    let mut n = 0u64;
    for s in reader.samples() {
        s?;
        n += 1;
    }
    Ok((n, info.channels, info.bits_per_sample))
}

fn collect(arg: &str, out: &mut Vec<PathBuf>) {
    let p = PathBuf::from(arg);
    if p.is_dir() {
        let mut v: Vec<PathBuf> = std::fs::read_dir(&p).expect("read dir")
            .filter_map(|e| e.ok().map(|e| e.path()))
            .filter(|p| p.extension().map_or(false, |e| e == "flac"))
            .collect();
        v.sort();
        out.extend(v);
    } else {
        out.push(p);
    }
}

fn main() {
    let mut files = Vec::new();
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.is_empty() {
        collect(concat!(env!("CARGO_MANIFEST_DIR"), "/../../testsamples/field"), &mut files);
    }
    for a in args.iter() { collect(a, &mut files); }

    for f in files.iter() {
        let size = std::fs::metadata(f).map(|m| m.len()).unwrap_or(0);
        let base = CURRENT.load(Ordering::SeqCst);
        PEAK.store(base, Ordering::SeqCst);
        let result = decode(f);
        let peak = PEAK.load(Ordering::SeqCst) - base;
        let name = f.file_name().unwrap().to_string_lossy();
        match result {
            Ok((n, ch, bps)) => println!("{:<28} ok     {} ch, {} bit, {} samples, file {} B, peak heap {} B",
                                         name, ch, bps, n, size, peak),
            Err(e) => println!("{:<28} error  {:?}, file {} B, peak heap {} B", name, e, size, peak),
        }
    }
}
