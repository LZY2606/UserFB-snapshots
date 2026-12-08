//! End-to-end crash-recovery and durability regression tests for the
//! commit log. These drive the public API and deliberately damage the on-disk
//! segment/index files to simulate unclean shutdowns and torn tails.

use commitlog::{message::MessageSet, CommitLog, LogOptions, ReadLimit};
use std::{
    fs::{self, OpenOptions},
    path::{Path, PathBuf},
    sync::atomic::{AtomicU64, Ordering},
};

static COUNTER: AtomicU64 = AtomicU64::new(0);

fn test_dir(tag: &str) -> PathBuf {
    let n = COUNTER.fetch_add(1, Ordering::Relaxed);
    let mut p = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    p.push("target");
    p.push("crash-tests");
    p.push(format!("{}-{}-{}", tag, std::process::id(), n));
    fs::create_dir_all(&p).unwrap();
    p
}

fn opts(dir: &Path, seg: usize, idx: usize) -> LogOptions {
    let mut o = LogOptions::new(dir);
    o.segment_max_bytes(seg).index_max_items(idx);
    o
}

/// Deterministic, non-empty payload with varied length/content.
fn payload(off: u64) -> Vec<u8> {
    let len = 40 + ((off * 37) % 130) as usize;
    let mut v = format!("msg-{:010}-", off).into_bytes();
    let mut x = off.wrapping_mul(0x9E3779B97F4A7C15);
    while v.len() < len {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        for _ in 0..8 {
            v.push(b'a' + (x % 26) as u8);
            x = x.wrapping_mul(6364136223846793005);
        }
    }
    v.truncate(len);
    v
}

/// Reads the whole log in chunks and returns `(offset, payload)` pairs with
/// strict offset continuity checked.
fn read_all(log: &CommitLog, limit: usize) -> Vec<(u64, Vec<u8>)> {
    let mut out = Vec::new();
    let mut pos = 0u64;
    loop {
        let buf = log
            .read(pos, ReadLimit::max_bytes(limit))
            .unwrap_or_else(|e| panic!("read at {} failed: {:?}", pos, e));
        if buf.len() == 0 {
            break;
        }
        for m in buf.iter() {
            assert_eq!(m.offset(), pos, "offset discontinuity at {}", pos);
            assert_eq!(m.payload(), &payload(pos)[..], "payload mismatch at {}", pos);
            out.push((pos, m.payload().to_vec()));
            pos += 1;
        }
        assert!(pos < 1_000_000, "runaway read");
    }
    out
}

fn list_files(dir: &Path, ext: &str) -> Vec<(u64, PathBuf)> {
    let mut v: Vec<(u64, PathBuf)> = fs::read_dir(dir)
        .unwrap()
        .filter_map(|e| e.ok())
        .map(|e| e.path())
        .filter(|p| p.extension().map(|x| x == ext).unwrap_or(false))
        .map(|p| {
            let b: u64 = p.file_stem().unwrap().to_str().unwrap().parse().unwrap();
            (b, p)
        })
        .collect();
    v.sort();
    v
}

#[derive(Debug, Clone, Copy)]
struct Frame {
    off: u64,
    start: usize,
    end: usize,
}

fn le_u64(b: &[u8]) -> u64 {
    u64::from_le_bytes([b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]])
}

fn le_u32(b: &[u8]) -> u32 {
    u32::from_le_bytes([b[0], b[1], b[2], b[3]])
}

/// Parses complete frames in a segment file (mirrors the on-disk layout).
fn parse_frames(path: &Path) -> Vec<Frame> {
    let b = fs::read(path).unwrap();
    let mut out = Vec::new();
    let mut pos = 2usize;
    while pos + 20 <= b.len() {
        let off = le_u64(&b[pos..pos + 8]);
        let size = le_u32(&b[pos + 8..pos + 12]) as usize;
        let end = pos + 20 + size;
        if end > b.len() {
            break;
        }
        out.push(Frame { off, start: pos, end });
        pos = end;
    }
    out
}

fn set_len(path: &Path, n: u64) {
    OpenOptions::new()
        .write(true)
        .open(path)
        .unwrap()
        .set_len(n)
        .unwrap();
}

fn remove(path: &Path) {
    let _ = fs::remove_file(path);
}

fn write_bytes(path: &Path, bytes: &[u8]) {
    fs::write(path, bytes).unwrap();
}

/// Writes `n` messages one by one, flushing every `flush_every` messages.
fn write_msgs(dir: &Path, seg: usize, idx: usize, n: u64, flush_every: u64) -> CommitLog {
    let mut log = CommitLog::new(opts(dir, seg, idx)).unwrap();
    for i in 0..n {
        let o = log.append_msg(payload(i)).unwrap();
        assert_eq!(o, i);
        if flush_every > 0 && (i + 1) % flush_every == 0 {
            log.flush().unwrap();
        }
    }
    log.flush().unwrap();
    log
}

/// Reopen and verify the recovered log contains exactly `want` contiguous,
/// byte-exact messages; then append `more` messages, read them immediately,
/// flush and reopen once more.
fn verify_recover_and_continue(dir: &Path, seg: usize, idx: usize, want: u64, more: u64) {
    let mut log = CommitLog::new(opts(dir, seg, idx)).expect("reopen after damage must succeed");
    assert_eq!(log.next_offset(), want, "next_offset after recovery");

    let got = read_all(&log, 700);
    assert_eq!(got.len() as u64, want, "readable count != recovered offset");
    for (off, p) in &got {
        assert_eq!(p, &payload(*off)[..]);
    }
    // A second read with a large limit must agree.
    let got2 = read_all(&log, 1 << 20);
    assert_eq!(got2.len() as u64, want);

    // New writes are immediately readable without an explicit flush.
    for i in 0..more {
        let o = log.append_msg(payload(want + i)).unwrap();
        assert_eq!(o, want + i);
        let b = log.read(o, ReadLimit::max_bytes(4096)).unwrap();
        let m = b.iter().next().expect("message readable right after append");
        assert_eq!(m.offset(), o);
        assert_eq!(m.payload(), &payload(o)[..]);
    }
    // More single-message appends (the production workload), each immediately
    // readable without an explicit flush.
    for i in more..more + 10 {
        let o = log.append_msg(payload(want + i)).unwrap();
        assert_eq!(o, want + i);
        let b = log.read(o, ReadLimit::max_bytes(4096)).unwrap();
        let m = b.iter().next().expect("message readable right after append");
        assert_eq!(m.offset(), o);
        assert_eq!(m.payload(), &payload(o)[..]);
    }
    log.flush().unwrap();
    drop(log);

    // Second reopen: everything (recovered + newly written) survives.
    let total = want + more + 10;
    let log = CommitLog::new(opts(dir, seg, idx)).expect("second reopen must succeed");
    assert_eq!(log.next_offset(), total);
    let got = read_all(&log, 1 << 16);
    assert_eq!(got.len() as u64, total);
    for (off, p) in &got {
        assert_eq!(p, &payload(*off)[..]);
    }
}

#[test]
fn clean_reopen_and_read_after_append() {
    let dir = test_dir("clean");
    {
        let mut log = CommitLog::new(opts(&dir, 4096, 32)).unwrap();
        for i in 0..120u64 {
            log.append_msg(payload(i)).unwrap();
            if i % 17 == 0 {
                log.flush().unwrap();
            }
        }
        log.flush().unwrap();
    }
    {
        let mut log = CommitLog::new(opts(&dir, 4096, 32)).unwrap();
        assert_eq!(log.next_offset(), 120);
        let got = read_all(&log, 512);
        assert_eq!(got.len(), 120);
        // append without flush must be readable in-process
        let o = log.append_msg(payload(120)).unwrap();
        assert_eq!(o, 120);
        let b = log.read(120, ReadLimit::max_bytes(4096)).unwrap();
        assert_eq!(b.iter().next().unwrap().payload(), &payload(120)[..]);
        log.flush().unwrap();
    }
    {
        let log = CommitLog::new(opts(&dir, 4096, 32)).unwrap();
        assert_eq!(log.next_offset(), 121);
        let got = read_all(&log, 4096);
        assert_eq!(got.len(), 121);
    }
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn torn_tail_cut_mid_message() {
    let dir = test_dir("torn");
    let seg = 2048usize;
    let idx = 32usize;
    // 100 flushed (acknowledged) messages, then 60 unflushed batch writes that
    // land on disk through the batch path.
    {
        let mut log = CommitLog::new(opts(&dir, seg, idx)).unwrap();
        for i in 0..100u64 {
            log.append_msg(payload(i)).unwrap();
        }
        log.flush().unwrap();
        let mut bb = commitlog::message::MessageBuf::default();
        for i in 100..160u64 {
            bb.push(payload(i)).unwrap();
            if (i - 99) % 4 == 0 {
                log.append(&mut bb).unwrap();
                bb.clear();
            }
        }
        if bb.len() > 0 {
            log.append(&mut bb).unwrap();
        }
        // drop without a final flush: simulates kill -9 / power loss after
        // the unacked writes reached the page cache.
    }

    let segs = list_files(&dir, "log");
    let (_base, sp) = segs.last().unwrap().clone();
    let frames = parse_frames(&sp);

    // Find the end of the last acknowledged (offset < 100) frame in the last
    // segment; damage starts strictly after that boundary.
    let acked_end = frames
        .iter()
        .filter(|f| f.off < 100)
        .map(|f| f.end)
        .max()
        .unwrap_or(2)
        .max(2);
    let flen = fs::metadata(&sp).unwrap().len() as usize;

    // Cut at several arbitrary points in the unacked tail, including inside a
    // message and at a frame boundary.
    for cut in [
        acked_end + 1,
        acked_end + 7,
        acked_end + 20,
        acked_end + 33,
        (acked_end + flen) / 2,
        flen.saturating_sub(1).max(acked_end + 1),
    ] {
        if cut >= flen {
            continue;
        }
        let d = test_dir(&format!("torn-cut-{}", cut));
        // Copy the whole damaged tree into a fresh dir so each cut is isolated.
        copy_dir(&dir, &d);
        let dsegs = list_files(&d, "log");
        let (_, dsp) = dsegs.last().unwrap();
        set_len(dsp, cut as u64);
        // Reopen: all 100 acked messages must survive; recovery returns a dense
        // prefix of whatever complete frames remain.
        let log = CommitLog::new(opts(&d, seg, idx)).expect("reopen after torn cut");
        let next = log.next_offset();
        assert!(next >= 100, "acked messages lost: next={}", next);
        let got = read_all(&log, 700);
        assert_eq!(got.len() as u64, next);
        for (off, p) in &got {
            assert_eq!(p, &payload(*off)[..]);
        }
        drop(log);
        let _ = fs::remove_dir_all(&d);
    }

    // Also verify the original tree with a single mid-tail cut + continue.
    let cut = (acked_end + flen) / 2;
    if cut < flen {
        set_len(&sp, cut as u64);
    }
    let recovered = {
        let log = CommitLog::new(opts(&dir, seg, idx)).unwrap();
        let n = log.next_offset();
        assert!(n >= 100);
        n
    };
    verify_recover_and_continue(&dir, seg, idx, recovered, 25);
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn zero_and_garbage_tail_is_discarded() {
    let dir = test_dir("zero-tail");
    let seg = 2048usize;
    let idx = 32usize;
    write_msgs(&dir, seg, idx, 90, 20);

    let segs = list_files(&dir, "log");
    let (_, sp) = segs.last().unwrap().clone();
    let mut b = fs::read(&sp).unwrap();
    // append a patch of zeros and random-ish residue bytes
    b.extend_from_slice(&[0u8; 40]);
    b.extend_from_slice(&[0xff, 0x10, 0x20, 0x00, 0x7f, 0x00, 0x00, 0x00]);
    write_bytes(&sp, &b);

    let mut log = CommitLog::new(opts(&dir, seg, idx)).expect("reopen with zero tail");
    assert_eq!(log.next_offset(), 90);
    let got = read_all(&log, 1024);
    assert_eq!(got.len(), 90);
    for (off, p) in &got {
        assert_eq!(p, &payload(*off)[..]);
    }
    log.flush().unwrap();
    drop(log);
    // the zero/garbage tail must have been truncated away
    let len = fs::metadata(&sp).unwrap().len();
    let frames = parse_frames(&sp);
    let expected_end = frames.last().map(|f| f.end).unwrap_or(2) as u64;
    assert_eq!(len, expected_end, "damaged tail not truncated");
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn active_index_zeroed_tail_rebuilt_from_segment() {
    let dir = test_dir("idx-zero");
    let seg = 2048usize;
    let idx = 32usize;
    write_msgs(&dir, seg, idx, 150, 25);

    let segs = list_files(&dir, "log");
    let (base, sp) = segs.last().unwrap().clone();
    let ip = dir.join(format!("{:020}.index", base));

    // Zero all index entries for offsets >= 120 (lost index pages), and cut
    // the segment a little into the tail like the idxlost injection.
    let mut ib = fs::read(&ip).unwrap();
    let mut i = 0;
    while i + 8 <= ib.len() {
        let rel = le_u32(&ib[i..i + 4]) as u64;
        let fp = le_u32(&ib[i + 4..i + 8]);
        if (rel != 0 || fp != 0) && base + rel >= 120 {
            ib[i..i + 8].fill(0);
        }
        i += 8;
    }
    write_bytes(&ip, &ib);
    let frames = parse_frames(&sp);
    if let Some(f) = frames.iter().find(|f| f.off == 140) {
        let cut = (f.start + 21).min(f.end.saturating_sub(1));
        set_len(&sp, cut as u64);
    }

    let mut log = CommitLog::new(opts(&dir, seg, idx)).expect("reopen with zeroed index");
    let next = log.next_offset();
    assert!(next >= 120, "acked index range lost: next={}", next);
    let got = read_all(&log, 700);
    assert_eq!(got.len() as u64, next);
    for (off, p) in &got {
        assert_eq!(p, &payload(*off)[..]);
    }
    verify_recover_and_continue(&dir, seg, idx, next, 20);
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn missing_index_files_are_rebuilt() {
    let dir = test_dir("missing-idx");
    let seg = 1500usize;
    let idx = 16usize;
    write_msgs(&dir, seg, idx, 120, 30);

    let indexes = list_files(&dir, "index");
    assert!(indexes.len() >= 2, "expected several rolled segments");

    // Delete a closed (non-active) index and the active index entirely.
    let active_base = indexes.last().unwrap().0;
    for (base, p) in &indexes {
        if *base != active_base {
            remove(p);
        }
    }
    remove(&dir.join(format!("{:020}.index", active_base)));

    let log = CommitLog::new(opts(&dir, seg, idx)).expect("reopen with missing indexes");
    let next = log.next_offset();
    assert_eq!(next, 120);
    let got = read_all(&log, 800);
    assert_eq!(got.len(), 120);
    for (off, p) in &got {
        assert_eq!(p, &payload(*off)[..]);
    }
    drop(log);

    // Index files must have been recreated for every segment.
    let after = list_files(&dir, "index");
    assert_eq!(after.len(), list_files(&dir, "log").len());
    verify_recover_and_continue(&dir, seg, idx, 120, 15);
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn empty_and_header_only_roll_residue_is_removed() {
    for variant in 0..3 {
        let dir = test_dir(&format!("roll-residue-{}", variant));
        let seg = 1200usize;
        let idx = 16usize;
        let log = write_msgs(&dir, seg, idx, 60, 20);
        let next_off = log.next_offset();
        drop(log);

        let max_seg_base = list_files(&dir, "log").last().unwrap().0;
        assert!(max_seg_base < next_off);
        let residue_base = next_off; // the base a roll at offset next_off would use
        let rlog = dir.join(format!("{:020}.log", residue_base));
        let ridx = dir.join(format!("{:020}.index", residue_base));

        match variant {
            0 => {
                // completely empty segment file, no index
                write_bytes(&rlog, &[]);
            }
            1 => {
                // header-only segment + zero-length index
                write_bytes(&rlog, &[0xff, 0xff]);
                write_bytes(&ridx, &[]);
            }
            2 => {
                // header-only segment + preallocated zero index
                write_bytes(&rlog, &[0xff, 0xff]);
                write_bytes(&ridx, &vec![0u8; 128]);
            }
            _ => unreachable!(),
        }

        let mut log = CommitLog::new(opts(&dir, seg, idx))
            .unwrap_or_else(|e| panic!("variant {} reopen failed: {}", variant, e));
        assert_eq!(
            log.next_offset(),
            next_off,
            "variant {}: residue must not shift offsets",
            variant
        );
        let got = read_all(&log, 700);
        assert_eq!(got.len() as u64, next_off, "variant {}", variant);
        for (off, p) in &got {
            assert_eq!(p, &payload(*off)[..], "variant {}", variant);
        }
        // residue files are cleaned up
        assert!(!rlog.exists(), "variant {} residue log not removed", variant);
        assert!(!ridx.exists(), "variant {} residue index not removed", variant);

        verify_recover_and_continue(&dir, seg, idx, next_off, 12);
        let _ = fs::remove_dir_all(&dir);
    }
}

#[test]
fn zero_length_active_index_with_data_segment_rebuilds() {
    let dir = test_dir("zero-idx-file");
    let seg = 2048usize;
    let idx = 32usize;
    write_msgs(&dir, seg, idx, 70, 20);

    let (base, _) = *list_files(&dir, "index").last().unwrap();
    let ip = dir.join(format!("{:020}.index", base));
    write_bytes(&ip, &[]);

    let log = CommitLog::new(opts(&dir, seg, idx)).expect("reopen with 0-byte index");
    assert_eq!(log.next_offset(), 70);
    let got = read_all(&log, 1024);
    assert_eq!(got.len(), 70);
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn truncate_and_trim_after_recovery() {
    let dir = test_dir("truncate-after-recovery");
    let seg = 900usize;
    let idx = 16usize;
    write_msgs(&dir, seg, idx, 100, 25);

    // Damage the active tail a bit.
    let segs = list_files(&dir, "log");
    let (_, sp) = segs.last().unwrap().clone();
    let flen = fs::metadata(&sp).unwrap().len();
    set_len(&sp, (flen - 37).max(2));

    let mut log = CommitLog::new(opts(&dir, seg, idx)).expect("reopen");
    let recovered = log.next_offset();
    assert!(recovered >= 80);

    // Truncate to an offset inside the recovered range.
    let target = recovered - 10;
    log.truncate(target).expect("truncate after recovery");
    assert_eq!(log.last_offset(), Some(target));
    let got = read_all(&log, 1024);
    assert_eq!(got.len() as u64, target + 1);

    // Trim segments before an early offset; must stay consistent.
    log.trim_segments_before(5).expect("trim after recovery");
    let b = log.read(0, ReadLimit::max_bytes(1 << 20)).unwrap();
    let first = b.iter().next().map(|m| m.offset()).unwrap_or(target + 1);
    assert!(first <= 5, "trim did not advance min offset: {}", first);
    log.flush().unwrap();
    drop(log);

    let log = CommitLog::new(opts(&dir, seg, idx)).expect("reopen after truncate/trim");
    let got = read_all(&log, 1 << 16);
    for (off, p) in &got {
        assert_eq!(p, &payload(*off)[..]);
    }
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn batch_append_after_recovery() {
    // The generic batch path must keep working after recovery when the segment
    // is large enough for the whole batch (as in production and logcheck).
    let dir = test_dir("batch-after-recover");
    let seg = 16_384usize;
    let idx = 64usize;
    write_msgs(&dir, seg, idx, 80, 20);

    // Damage the active tail and recover.
    let segs = list_files(&dir, "log");
    let (_, sp) = segs.last().unwrap().clone();
    let flen = fs::metadata(&sp).unwrap().len();
    set_len(&sp, flen.saturating_sub(50).max(2));

    let mut log = CommitLog::new(opts(&dir, seg, idx)).unwrap();
    let want = log.next_offset();
    let mut bb = commitlog::message::MessageBuf::default();
    for i in 0..20u64 {
        bb.push(payload(want + i)).unwrap();
    }
    let r = log.append(&mut bb).unwrap();
    assert_eq!(r.first(), want);
    assert_eq!(r.len(), 20);
    log.flush().unwrap();
    drop(log);

    let log = CommitLog::new(opts(&dir, seg, idx)).unwrap();
    assert_eq!(log.next_offset(), want + 20);
    let got = read_all(&log, 1 << 16);
    assert_eq!(got.len() as u64, want + 20);
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn interleaved_append_and_batch_with_many_reopens() {
    let dir = test_dir("interleaved-strict");
    let seg = 4096usize;
    let idx = 16usize;
    let mut total = 0u64;
    for _round in 0..6 {
        let mut log = CommitLog::new(opts(&dir, seg, idx)).unwrap();
        assert_eq!(log.next_offset(), total);
        for _ in 0..40 {
            log.append_msg(payload(total)).unwrap();
            total += 1;
        }
        let mut bb = commitlog::message::MessageBuf::default();
        for _ in 0..8 {
            bb.push(payload(total)).unwrap();
            total += 1;
        }
        log.append(&mut bb).unwrap();
        log.flush().unwrap();
        drop(log);

        let log = CommitLog::new(opts(&dir, seg, idx)).unwrap();
        assert_eq!(log.next_offset(), total);
        let got = read_all(&log, 900);
        assert_eq!(got.len() as u64, total);
        drop(log);
    }
    let _ = fs::remove_dir_all(&dir);
}

fn copy_dir(src: &Path, dst: &Path) {
    fs::create_dir_all(dst).unwrap();
    for e in fs::read_dir(src).unwrap() {
        let e = e.unwrap();
        let to = dst.join(e.file_name());
        if e.file_type().unwrap().is_dir() {
            copy_dir(&e.path(), &to);
        } else {
            fs::copy(e.path(), to).unwrap();
        }
    }
}
