// Memory-budget regression test for malformed MP4 sample tables.
//
// A tiny (<= 4 KiB) file whose sample-table boxes declare huge or conflicting
// counts used to make the parser reserve gigabytes up front, which shows up as
// an OOM kill on systems with a memory limit even though the file is only a
// few hundred bytes. This test builds several worst-case files in memory and
// checks the total heap requested from `mp4parse_new` through building every
// track's index table stays under 256 KiB.
//
// The allocation counter is a global allocator, so this file contains a single
// `#[test]` to keep concurrent tests from polluting the measurement.

use mp4parse_capi::*;
use std::alloc::{GlobalAlloc, Layout, System};
use std::io::Read;
use std::sync::atomic::{AtomicUsize, Ordering::Relaxed};

struct Counting;
static LIVE: AtomicUsize = AtomicUsize::new(0);
static TOTAL: AtomicUsize = AtomicUsize::new(0);

unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        let p = System.alloc(l);
        if !p.is_null() {
            TOTAL.fetch_add(l.size(), Relaxed);
            LIVE.fetch_add(l.size(), Relaxed);
        }
        p
    }
    unsafe fn alloc_zeroed(&self, l: Layout) -> *mut u8 {
        let p = System.alloc_zeroed(l);
        if !p.is_null() {
            TOTAL.fetch_add(l.size(), Relaxed);
            LIVE.fetch_add(l.size(), Relaxed);
        }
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
            TOTAL.fetch_add(n, Relaxed);
            LIVE.fetch_add(n, Relaxed);
        }
        q
    }
}
#[global_allocator]
static A: Counting = Counting;

type Cur<'a> = std::io::Cursor<&'a [u8]>;
extern "C" fn vec_read(buf: *mut u8, size: usize, userdata: *mut std::os::raw::c_void) -> isize {
    let input: &mut Cur = unsafe { &mut *(userdata as *mut _) };
    let buf = unsafe { std::slice::from_raw_parts_mut(buf, size) };
    match input.read(buf) {
        Ok(n) => n as isize,
        Err(_) => -1,
    }
}

fn boxed(typ: &[u8; 4], payload: &[u8]) -> Vec<u8> {
    let mut v = Vec::with_capacity(8 + payload.len());
    v.extend_from_slice(&((8 + payload.len()) as u32).to_be_bytes());
    v.extend_from_slice(typ);
    v.extend_from_slice(payload);
    v
}

fn full(typ: &[u8; 4], payload: &[u8]) -> Vec<u8> {
    let mut p = vec![0u8; 4]; // version 0, flags 0
    p.extend_from_slice(payload);
    boxed(typ, &p)
}

fn u32be(v: u32) -> [u8; 4] {
    v.to_be_bytes()
}

/// Build a minimal one-video-track MP4 whose sample tables are described by
/// the supplied `stsz`, `stts`, `stsc` and `stco` payloads. `ctts` is included
/// when `with_ctts` is set to exercise the composition reordering path.
fn build_mp4(
    stsz_payload: &[u8],
    stts_payload: &[u8],
    stsc_payload: &[u8],
    stco_entries: &[u32],
    with_ctts: bool,
) -> Vec<u8> {
    let mut ftyp = Vec::new();
    ftyp.extend_from_slice(b"isom");
    ftyp.extend_from_slice(&u32be(0x200));
    ftyp.extend_from_slice(b"isomiso2avc1mp41");
    let ftyp = boxed(b"ftyp", &ftyp);

    let mut mvhd_body = Vec::new();
    mvhd_body.extend_from_slice(&u32be(0));
    mvhd_body.extend_from_slice(&u32be(0));
    mvhd_body.extend_from_slice(&u32be(1000));
    mvhd_body.extend_from_slice(&u32be(1000));
    mvhd_body.extend_from_slice(&[0u8; 80]);
    let mvhd = full(b"mvhd", &mvhd_body);

    let mut tkhd_body = Vec::new();
    tkhd_body.extend_from_slice(&u32be(0));
    tkhd_body.extend_from_slice(&u32be(0));
    tkhd_body.extend_from_slice(&u32be(1));
    tkhd_body.extend_from_slice(&u32be(0));
    tkhd_body.extend_from_slice(&u32be(1000));
    tkhd_body.extend_from_slice(&[0u8; 60]);
    let tkhd = full(b"tkhd", &tkhd_body);

    let mut mdhd_body = Vec::new();
    mdhd_body.extend_from_slice(&u32be(0));
    mdhd_body.extend_from_slice(&u32be(0));
    mdhd_body.extend_from_slice(&u32be(1000));
    mdhd_body.extend_from_slice(&u32be(1000));
    mdhd_body.extend_from_slice(&[0u8; 4]);
    let mdhd = full(b"mdhd", &mdhd_body);

    let mut hdlr_body = Vec::new();
    hdlr_body.extend_from_slice(&u32be(0));
    hdlr_body.extend_from_slice(b"vide");
    hdlr_body.extend_from_slice(&[0u8; 12]);
    hdlr_body.push(0);
    let hdlr = full(b"hdlr", &hdlr_body);

    let mut vmhd_body = [0u8; 8];
    vmhd_body[0] = 0; // version 0
    let vmhd = full(b"vmhd", &vmhd_body);

    // dref with a single self-contained url entry.
    let url = full(b"url ", &[]);
    let mut dref_body = Vec::new();
    dref_body.extend_from_slice(&u32be(1));
    dref_body.extend_from_slice(&url);
    let dref = full(b"dref", &dref_body);
    let dinf = boxed(b"dinf", &dref);

    // Minimal avc1 sample entry.
    let mut avc1_body = vec![0u8; 6];
    avc1_body.extend_from_slice(&u32be(1)[2..]); // data_reference_index = 1
    avc1_body.extend_from_slice(&[0u8; 16]);
    avc1_body.extend_from_slice(&u32be(320)[2..]);
    avc1_body.extend_from_slice(&u32be(240)[2..]);
    avc1_body.extend_from_slice(&[0u8; 50]);
    let avc1 = boxed(b"avc1", &avc1_body);
    let mut stsd_body = Vec::new();
    stsd_body.extend_from_slice(&u32be(1));
    stsd_body.extend_from_slice(&avc1);
    let stsd = full(b"stsd", &stsd_body);

    let stts = full(b"stts", stts_payload);
    let stsc = full(b"stsc", stsc_payload);
    let stsz = full(b"stsz", stsz_payload);
    let mut stco_body = Vec::new();
    stco_body.extend_from_slice(&u32be(stco_entries.len() as u32));
    for e in stco_entries {
        stco_body.extend_from_slice(&u32be(*e));
    }
    let stco = full(b"stco", &stco_body);

    let mut stbl_body = Vec::new();
    stbl_body.extend_from_slice(&stsd);
    stbl_body.extend_from_slice(&stts);
    if with_ctts {
        let mut ctts_body = Vec::new();
        ctts_body.extend_from_slice(&u32be(1));
        ctts_body.extend_from_slice(&u32be(0xFFFF_FFFF)); // huge count
        ctts_body.extend_from_slice(&u32be(0));
        stbl_body.extend_from_slice(&full(b"ctts", &ctts_body));
    }
    stbl_body.extend_from_slice(&stsc);
    stbl_body.extend_from_slice(&stsz);
    stbl_body.extend_from_slice(&stco);
    let stbl = boxed(b"stbl", &stbl_body);

    let minf = boxed(b"minf", &{
        let mut v = Vec::new();
        v.extend_from_slice(&vmhd);
        v.extend_from_slice(&dinf);
        v.extend_from_slice(&stbl);
        v
    });
    let mdia = boxed(b"mdia", &{
        let mut v = Vec::new();
        v.extend_from_slice(&mdhd);
        v.extend_from_slice(&hdlr);
        v.extend_from_slice(&minf);
        v
    });
    let trak = boxed(b"trak", &{
        let mut v = Vec::new();
        v.extend_from_slice(&tkhd);
        v.extend_from_slice(&mdia);
        v
    });
    let moov = boxed(b"moov", &{
        let mut v = Vec::new();
        v.extend_from_slice(&mvhd);
        v.extend_from_slice(&trak);
        v
    });

    let mut file = Vec::new();
    file.extend_from_slice(&ftyp);
    file.extend_from_slice(&moov);
    file
}

/// Worst-case payloads that are internally consistent enough to reach the
/// sample-table builder but declare absurd quantities.
fn worst_cases() -> Vec<(&'static str, Vec<u8>)> {
    let mut cases = Vec::new();

    // Constant sample size with a count of ~4 billion and a matching stts and
    // stsc: the old code would allocate ~4 billion `Indice`s.
    let stsz = {
        let mut v = Vec::new();
        v.extend_from_slice(&u32be(1)); // sample_size = 1 (constant)
        v.extend_from_slice(&u32be(0xFFFF_FFF0));
        v
    };
    let stts = {
        let mut v = Vec::new();
        v.extend_from_slice(&u32be(1));
        v.extend_from_slice(&u32be(0xFFFF_FFF0));
        v.extend_from_slice(&u32be(1));
        v
    };
    let stsc = {
        let mut v = Vec::new();
        v.extend_from_slice(&u32be(1));
        v.extend_from_slice(&u32be(1));
        v.extend_from_slice(&u32be(0xFFFF_FFF0));
        v.extend_from_slice(&u32be(1));
        v
    };
    cases.push((
        "huge constant stsz",
        build_mp4(&stsz, &stts, &stsc, &[0], true),
    ));

    // Variable sample size claiming a huge count with only a few bytes.
    let stsz = {
        let mut v = Vec::new();
        v.extend_from_slice(&u32be(0));
        v.extend_from_slice(&u32be(0x2000_0000));
        v.extend_from_slice(&u32be(1));
        v.extend_from_slice(&u32be(1));
        v
    };
    cases.push((
        "huge variable stsz",
        build_mp4(&stsz, &stts, &stsc, &[0], false),
    ));

    // Maximal number of real stco entries in a <= 4 KiB file, each one chunk.
    let stsz = {
        let mut v = Vec::new();
        v.extend_from_slice(&u32be(1));
        v.extend_from_slice(&u32be(4000));
        v
    };
    let stts = {
        let mut v = Vec::new();
        v.extend_from_slice(&u32be(1));
        v.extend_from_slice(&u32be(4000));
        v.extend_from_slice(&u32be(1));
        v
    };
    let stsc = {
        let mut v = Vec::new();
        v.extend_from_slice(&u32be(1));
        v.extend_from_slice(&u32be(1));
        v.extend_from_slice(&u32be(1));
        v.extend_from_slice(&u32be(1));
        v
    };
    let offsets: Vec<u32> = (0..870).map(|i| i * 4).collect();
    cases.push((
        "870 chunks x 1 sample",
        build_mp4(&stsz, &stts, &stsc, &offsets, true),
    ));

    cases
}

fn measure(file: &[u8]) -> usize {
    let base = TOTAL.load(Relaxed);
    unsafe {
        let mut cur: Cur = std::io::Cursor::new(file);
        let io = Mp4parseIo {
            read: Some(vec_read),
            userdata: &mut cur as *mut _ as *mut _,
        };
        let mut parser = std::ptr::null_mut();
        let rv = mp4parse_new(&io, &mut parser);
        assert_ne!(rv, Mp4parseStatus::Oom, "Oom while opening a small file");
        if rv == Mp4parseStatus::Ok {
            let mut count = 0u32;
            mp4parse_get_track_count(parser, &mut count);
            for i in 0..count {
                let mut info = Mp4parseTrackInfo::default();
                if mp4parse_get_track_info(parser, i, &mut info) != Mp4parseStatus::Ok {
                    continue;
                }
                let mut indices = Mp4parseByteData::default();
                let status = mp4parse_get_indice_table(parser, info.track_id, &mut indices);
                assert_ne!(
                    status,
                    Mp4parseStatus::Oom,
                    "Oom building an index table for a small file"
                );
            }
            mp4parse_free(parser);
        }
    }
    TOTAL.load(Relaxed) - base
}

#[test]
fn small_malformed_files_stay_within_memory_budget() {
    const BUDGET: usize = 256 * 1024;
    for (name, file) in worst_cases() {
        assert!(
            file.len() <= 4096,
            "{name}: fixture is {} bytes",
            file.len()
        );
        let used = measure(&file);
        assert!(
            used <= BUDGET,
            "{name}: requested {used} bytes from a {}-byte file, budget is {BUDGET}",
            file.len()
        );
        // `measure` already asserts that neither opening the file nor building
        // a track's index table reported `Oom`; the point of these fixtures is
        // that huge declared counts are refused rather than allocated up front.
    }
}
