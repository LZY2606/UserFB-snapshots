use mp4parse_capi::*;
use std::alloc::{GlobalAlloc, Layout, System};
use std::io::Read;
use std::sync::atomic::{AtomicUsize, Ordering::Relaxed};

struct Counting;
static LIVE: AtomicUsize = AtomicUsize::new(0);
static PEAK: AtomicUsize = AtomicUsize::new(0);
static TOTAL: AtomicUsize = AtomicUsize::new(0);

unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        let p = System.alloc(l);
        if !p.is_null() { self.add(l.size()); }
        p
    }
    unsafe fn alloc_zeroed(&self, l: Layout) -> *mut u8 {
        let p = System.alloc_zeroed(l);
        if !p.is_null() { self.add(l.size()); }
        p
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        System.dealloc(p, l);
        LIVE.fetch_sub(l.size(), Relaxed);
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
        let q = System.realloc(p, l, n);
        if !q.is_null() {
            LIVE.fetch_sub(l.size(), Relaxed);
            self.add(n);
        }
        q
    }
}
impl Counting {
    fn add(&self, n: usize) {
        TOTAL.fetch_add(n, Relaxed);
        let v = LIVE.fetch_add(n, Relaxed) + n;
        PEAK.fetch_max(v, Relaxed);
    }
}
#[global_allocator]
static A: Counting = Counting;

type Cur<'a> = std::io::Cursor<&'a [u8]>;
extern "C" fn vec_read(buf: *mut u8, size: usize, ud: *mut std::os::raw::c_void) -> isize {
    let input: &mut Cur = unsafe { &mut *(ud as *mut _) };
    let buf = unsafe { std::slice::from_raw_parts_mut(buf, size) };
    match input.read(buf) { Ok(n) => n as isize, Err(_) => -1 }
}

fn fnv(h: &mut u64, v: u64) {
    for b in v.to_le_bytes() { *h ^= b as u64; *h = h.wrapping_mul(0x100000001b3); }
}

/// Print, for every file given on the command line, the parse status, each
/// track's sample index table status, entry count and a digest of its contents,
/// plus the heap bytes requested while doing so.
fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let samples = args.iter().any(|a| a == "--samples");
    for path in args.into_iter().filter(|a| a != "--samples") {
        let data = std::fs::read(&path).expect("read");
        let base_live = LIVE.load(Relaxed);
        PEAK.store(base_live, Relaxed);
        let base_total = TOTAL.load(Relaxed);
        let mut out = String::new();
        unsafe {
            let mut cur: Cur = std::io::Cursor::new(&data[..]);
            let io = Mp4parseIo { read: Some(vec_read), userdata: &mut cur as *mut _ as *mut _ };
            let mut p = std::ptr::null_mut();
            let rv = mp4parse_new(&io, &mut p);
            out.push_str(&format!("new={rv:?}"));
            if rv == Mp4parseStatus::Ok {
                let mut n = 0u32;
                mp4parse_get_track_count(p, &mut n);
                out.push_str(&format!(" tracks={n}"));
                for t in 0..n {
                    let mut info = Mp4parseTrackInfo::default();
                    let r = mp4parse_get_track_info(p, t, &mut info);
                    if r != Mp4parseStatus::Ok { out.push_str(&format!(" t{t}:info={r:?}")); continue; }
                    let mut idx = Mp4parseByteData::default();
                    let r = mp4parse_get_indice_table(p, info.track_id, &mut idx);
                    let mut h: u64 = 0xcbf29ce484222325;
                    if r == Mp4parseStatus::Ok {
                        for i in 0..idx.length {
                            let x = &*idx.indices.add(i);
                            fnv(&mut h, x.start_offset.0);
                            fnv(&mut h, x.end_offset.0);
                            fnv(&mut h, x.start_composition.0 as u64);
                            fnv(&mut h, x.end_composition.0 as u64);
                            fnv(&mut h, x.start_decode.0 as u64);
                            fnv(&mut h, x.sync as u64);
                            if samples {
                                println!(
                                    "  track {} #{}: bytes {}..{} decode {} composition {}..{} sync {}",
                                    info.track_id, i, x.start_offset.0, x.end_offset.0, x.start_decode.0,
                                    x.start_composition.0, x.end_composition.0, x.sync
                                );
                            }
                        }
                    }
                    out.push_str(&format!(" t{}:{:?}:{}:{:016x}", info.track_id, r, if r == Mp4parseStatus::Ok { idx.length } else { 0 }, h));
                }
                mp4parse_free(p);
            }
        }
        let total = TOTAL.load(Relaxed) - base_total;
        let peak = PEAK.load(Relaxed) - base_live;
        println!("{path}\t{out}\talloc_total={total}\talloc_peak={peak}\tsize={}", data.len());
    }
}
