// Decode every file given on the command line and print one summary line per file.
extern crate lewton;

use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::fs::File;
use std::io::BufReader;
use lewton::inside_ogg::OggStreamReader;

struct Counting;
static ALLOCS: AtomicUsize = AtomicUsize::new(0);
static BYTES: AtomicUsize = AtomicUsize::new(0);
unsafe impl GlobalAlloc for Counting {
	unsafe fn alloc(&self, l: Layout) -> *mut u8 {
		ALLOCS.fetch_add(1, Ordering::Relaxed);
		BYTES.fetch_add(l.size(), Ordering::Relaxed);
		System.alloc(l)
	}
	unsafe fn alloc_zeroed(&self, l: Layout) -> *mut u8 {
		ALLOCS.fetch_add(1, Ordering::Relaxed);
		BYTES.fetch_add(l.size(), Ordering::Relaxed);
		System.alloc_zeroed(l)
	}
	unsafe fn dealloc(&self, p: *mut u8, l: Layout) { System.dealloc(p, l) }
	unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
		ALLOCS.fetch_add(1, Ordering::Relaxed);
		BYTES.fetch_add(n, Ordering::Relaxed);
		System.realloc(p, l, n)
	}
}
#[global_allocator]
static GA: Counting = Counting;

fn cpu_us() -> u64 {
	let mut ru: libc_rusage = unsafe { std::mem::zeroed() };
	unsafe { getrusage(0, &mut ru) };
	(ru.ru_utime.0 * 1_000_000 + ru.ru_utime.1 as i64 + ru.ru_stime.0 * 1_000_000 + ru.ru_stime.1 as i64) as u64
}
#[repr(C)] struct libc_rusage { ru_utime: (i64, i32), ru_stime: (i64, i32), _rest: [i64; 14] }
extern "C" { fn getrusage(who: i32, r: *mut libc_rusage) -> i32; }

fn fnv(h: &mut u64, v: i16) {
	for b in v.to_le_bytes().iter() { *h ^= *b as u64; *h = h.wrapping_mul(0x100000001b3); }
}

fn decode(path: &str) -> (String, u64, u64) {
	let f = match File::open(path) { Ok(f) => f, Err(e) => return (format!("io:{}", e), 0, 0) };
	let mut srr = match OggStreamReader::new(BufReader::new(f)) {
		Ok(s) => s,
		Err(e) => return (format!("err:{:?}", e), 0, 0),
	};
	let mut h = 0xcbf29ce484222325u64;
	let mut n = 0u64;
	loop {
		match srr.read_dec_packet_itl() {
			Ok(Some(p)) => { n += p.len() as u64; for s in p { fnv(&mut h, s); } },
			Ok(None) => return ("ok".into(), n, h),
			Err(e) => return (format!("err:{:?}", e), n, h),
		}
	}
}

fn main() {
	std::panic::set_hook(Box::new(|_| {}));
	for path in std::env::args().skip(1) {
		let a0 = ALLOCS.load(Ordering::Relaxed);
		let b0 = BYTES.load(Ordering::Relaxed);
		let t0 = cpu_us();
		let r = std::panic::catch_unwind(|| decode(&path));
		let t1 = cpu_us();
		let (status, n, h) = match r { Ok(v) => v, Err(e) => {
			let m = e.downcast_ref::<String>().cloned().or(e.downcast_ref::<&str>().map(|s| s.to_string())).unwrap_or_default();
			(format!("PANIC:{}", m.replace(' ', "_")), 0, 0) } };
		let name = std::path::Path::new(&path).file_name().unwrap().to_string_lossy().into_owned();
		println!("{} {} samples={} pcm={:016x} allocs={} alloc_kib={} cpu_ms={:.1}", name, status, n, h,
			ALLOCS.load(Ordering::Relaxed) - a0, (BYTES.load(Ordering::Relaxed) - b0) / 1024, (t1 - t0) as f64 / 1000.0);
	}
}
