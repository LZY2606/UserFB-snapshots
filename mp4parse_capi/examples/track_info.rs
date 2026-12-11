// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! Print what the C API reports for every track of each file given on the
//! command line, one line per file, together with heap statistics gathered
//! while parsing: the peak number of live heap bytes and the largest single
//! allocation request (whether or not the allocator could satisfy it).

use mp4parse_capi::*;
use std::alloc::{GlobalAlloc, Layout, System};
use std::io::Read;
use std::sync::atomic::{AtomicUsize, Ordering::Relaxed};

struct Counting;
static LIVE: AtomicUsize = AtomicUsize::new(0);
static PEAK: AtomicUsize = AtomicUsize::new(0);
static MAXREQ: AtomicUsize = AtomicUsize::new(0);

unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        MAXREQ.fetch_max(l.size(), Relaxed);
        let p = System.alloc(l);
        if !p.is_null() {
            self.add(l.size());
        }
        p
    }
    unsafe fn alloc_zeroed(&self, l: Layout) -> *mut u8 {
        MAXREQ.fetch_max(l.size(), Relaxed);
        let p = System.alloc_zeroed(l);
        if !p.is_null() {
            self.add(l.size());
        }
        p
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        System.dealloc(p, l);
        LIVE.fetch_sub(l.size(), Relaxed);
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
        MAXREQ.fetch_max(n, Relaxed);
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
        let v = LIVE.fetch_add(n, Relaxed) + n;
        PEAK.fetch_max(v, Relaxed);
    }
}
#[global_allocator]
static A: Counting = Counting;

extern "C" fn file_read(buf: *mut u8, size: usize, ud: *mut std::os::raw::c_void) -> isize {
    let input: &mut std::fs::File = unsafe { &mut *(ud as *mut _) };
    let buf = unsafe { std::slice::from_raw_parts_mut(buf, size) };
    match input.read(buf) {
        Ok(n) => n as isize,
        Err(_) => -1,
    }
}

fn bytes(d: &Mp4parseByteData) -> String {
    if d.length == 0 || d.data.is_null() {
        return "-".to_string();
    }
    let s = unsafe { std::slice::from_raw_parts(d.data, d.length) };
    if s.len() <= 48 {
        s.iter().map(|b| format!("{b:02x}")).collect()
    } else {
        let mut h: u64 = 0xcbf29ce484222325;
        for b in s {
            h ^= *b as u64;
            h = h.wrapping_mul(0x100000001b3);
        }
        format!("{}B:{h:016x}", s.len())
    }
}

fn describe(path: &str) -> String {
    let mut file = std::fs::File::open(path).expect("open");
    let mut out = String::new();
    unsafe {
        let io = Mp4parseIo {
            read: Some(file_read),
            userdata: &mut file as *mut _ as *mut _,
        };
        let mut p = std::ptr::null_mut();
        let rv = mp4parse_new(&io, &mut p);
        out.push_str(&format!("new={rv:?}"));
        if rv != Mp4parseStatus::Ok {
            return out;
        }
        let mut n = 0u32;
        mp4parse_get_track_count(p, &mut n);
        out.push_str(&format!(" tracks={n}"));
        for t in 0..n {
            let mut info = Mp4parseTrackInfo::default();
            let r = mp4parse_get_track_info(p, t, &mut info);
            out.push_str(&format!(" | t{t} {r:?} {:?}", info.track_type));
            if r != Mp4parseStatus::Ok {
                continue;
            }
            match info.track_type {
                Mp4parseTrackType::Audio => {
                    let mut a = Mp4parseTrackAudioInfo::default();
                    let r = mp4parse_get_track_audio_info(p, t, &mut a);
                    out.push_str(&format!(" audio={r:?}"));
                    if r == Mp4parseStatus::Ok && !a.sample_info.is_null() {
                        let s = std::slice::from_raw_parts(a.sample_info, a.sample_info_count as usize);
                        for (i, e) in s.iter().enumerate() {
                            out.push_str(&format!(
                                " [{i} {:?} ch={} bits={} rate={} prof={} ext={} csc={} extra={}]",
                                e.codec_type,
                                e.channels,
                                e.bit_depth,
                                e.sample_rate,
                                e.profile,
                                e.extended_profile,
                                bytes(&e.codec_specific_config),
                                bytes(&e.extra_data)
                            ));
                        }
                    }
                }
                Mp4parseTrackType::Video => {
                    let mut v = Mp4parseTrackVideoInfo::default();
                    let r = mp4parse_get_track_video_info(p, t, &mut v);
                    out.push_str(&format!(" video={r:?}"));
                    if r == Mp4parseStatus::Ok && !v.sample_info.is_null() {
                        let s = std::slice::from_raw_parts(v.sample_info, v.sample_info_count as usize);
                        for (i, e) in s.iter().enumerate() {
                            out.push_str(&format!(
                                " [{i} {:?} {}x{} extra={}]",
                                e.codec_type,
                                e.image_width,
                                e.image_height,
                                bytes(&e.extra_data)
                            ));
                        }
                    }
                }
                _ => {}
            }
        }
        let mut pssh = Mp4parsePsshInfo::default();
        let r = mp4parse_get_pssh_info(p, &mut pssh);
        out.push_str(&format!(" | pssh={r:?} {}", bytes(&pssh.data)));
        mp4parse_free(p);
    }
    out
}

fn main() {
    for path in std::env::args().skip(1) {
        let base = LIVE.load(Relaxed);
        PEAK.store(base, Relaxed);
        MAXREQ.store(0, Relaxed);
        let line = describe(&path);
        println!(
            "{path}: {line} || peak_heap={} max_alloc={}",
            PEAK.load(Relaxed) - base,
            MAXREQ.load(Relaxed)
        );
    }
}
