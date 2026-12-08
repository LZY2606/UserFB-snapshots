// logcheck: replays unclean shutdowns of a commit log and measures small-message append throughput.
//
//   cargo run --release -- crash      # kill the writer mid-stream, damage the unsynced tail, reopen and verify
//   cargo run --release -- bench      # append 100k small messages one by one
use commitlog::{message::MessageBuf, message::MessageSet, CommitLog, LogOptions, ReadLimit};
use std::fs::{self, OpenOptions};
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn range(&mut self, lo: u64, hi: u64) -> u64 {
        lo + self.next() % (hi - lo)
    }
}

fn mix(x: u64) -> u64 {
    let mut z = x.wrapping_add(0x9E3779B97F4A7C15);
    z = (z ^ (z >> 30)).wrapping_mul(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27)).wrapping_mul(0x94D049BB133111EB);
    z ^ (z >> 31)
}

fn payload(off: u64) -> Vec<u8> {
    let h = mix(off);
    let len = 24 + (h % 200) as usize;
    let mut v = Vec::with_capacity(len);
    let head = format!("m{}:", off);
    v.extend_from_slice(head.as_bytes());
    let mut s = h;
    while v.len() < len {
        s = mix(s);
        v.push(b'a' + (s % 26) as u8);
    }
    v.truncate(len.max(head.len()));
    v
}

fn opts(dir: &Path, seg: usize, idx: usize) -> LogOptions {
    let mut o = LogOptions::new(dir);
    o.segment_max_bytes(seg).index_max_items(idx);
    o
}

// writer <dir> <seed> <abort_after> <seg> <idx> <flush_every>
fn writer(a: &[String]) {
    let dir = PathBuf::from(&a[0]);
    let mut rng = Rng(a[1].parse::<u64>().unwrap() | 1);
    let abort_after: u64 = a[2].parse().unwrap();
    let seg: usize = a[3].parse().unwrap();
    let idx: usize = a[4].parse().unwrap();
    let flush_every: u64 = a[5].parse().unwrap();
    let mut log = CommitLog::new(opts(&dir, seg, idx)).expect("open");
    let mut n: u64 = 0;
    let mut since = 0u64;
    let out = std::io::stdout();
    while n < abort_after {
        if rng.range(0, 3) == 0 {
            let o = log.append_msg(payload(n)).expect("append_msg");
            assert_eq!(o, n, "append_msg offset");
            n += 1;
            since += 1;
        } else {
            let k = rng.range(1, 9).min(abort_after - n);
            let mut buf = MessageBuf::default();
            for i in 0..k {
                buf.push(payload(n + i)).unwrap();
            }
            let r = log.append(&mut buf).expect("append");
            assert_eq!(r.first(), n, "append offset");
            n += k;
            since += k;
        }
        if since >= flush_every {
            since = 0;
            log.flush().expect("flush");
            let mut l = out.lock();
            writeln!(l, "ACK {}", n).unwrap();
            l.flush().unwrap();
        }
    }
    // the process dies here: no destructors, no shutdown
    std::process::exit(77);
}

fn read_all(log: &CommitLog, limit: usize, upto: u64) -> Result<u64, String> {
    let mut pos = 0u64;
    loop {
        let buf = log
            .read(pos, ReadLimit::max_bytes(limit))
            .map_err(|e| format!("read({}) error: {:?}", pos, e))?;
        if buf.len() == 0 {
            break;
        }
        for m in buf.iter() {
            if m.offset() != pos {
                return Err(format!("expected offset {} got {}", pos, m.offset()));
            }
            if m.payload() != &payload(pos)[..] {
                return Err(format!("payload mismatch at offset {}", pos));
            }
            pos += 1;
        }
        if pos > upto + 100_000 {
            return Err("runaway read".into());
        }
    }
    Ok(pos)
}

// check <dir> <acked> <seg> <idx>
fn check(a: &[String]) {
    let dir = PathBuf::from(&a[0]);
    let acked: u64 = a[1].parse().unwrap();
    let seg: usize = a[2].parse().unwrap();
    let idx: usize = a[3].parse().unwrap();
    let res = (|| -> Result<String, String> {
        let mut log =
            CommitLog::new(opts(&dir, seg, idx)).map_err(|e| format!("reopen failed: {}", e))?;
        let next = log.next_offset();
        if next < acked {
            return Err(format!("lost acknowledged messages: next_offset {} < acked {}", next, acked));
        }
        for lim in [700usize, 1 << 20] {
            let got = read_all(&log, lim, next)?;
            if got != next {
                return Err(format!("readable messages {} != next_offset {} (limit {})", got, next, lim));
            }
        }
        // keep writing, read back immediately
        for i in 0..40u64 {
            let o = log
                .append_msg(payload(next + i))
                .map_err(|e| format!("append after reopen: {:?}", e))?;
            if o != next + i {
                return Err(format!("append after reopen got offset {} want {}", o, next + i));
            }
            let b = log
                .read(o, ReadLimit::max_bytes(4096))
                .map_err(|e| format!("read-after-append error: {:?}", e))?;
            match b.iter().next() {
                Some(m) if m.offset() == o && m.payload() == &payload(o)[..] => {}
                _ => return Err(format!("message {} not readable right after append", o)),
            }
        }
        let mut bb = MessageBuf::default();
        for i in 40..60u64 {
            bb.push(payload(next + i)).unwrap();
        }
        log.append(&mut bb).map_err(|e| format!("batch append after reopen: {:?}", e))?;
        log.flush().map_err(|e| format!("flush: {}", e))?;
        drop(log);
        let log = CommitLog::new(opts(&dir, seg, idx)).map_err(|e| format!("second reopen failed: {}", e))?;
        if log.next_offset() != next + 60 {
            return Err(format!("second reopen next_offset {} want {}", log.next_offset(), next + 60));
        }
        let got = read_all(&log, 1 << 16, next + 60)?;
        if got != next + 60 {
            return Err(format!("after second reopen readable {} want {}", got, next + 60));
        }
        Ok(format!("next={} acked={}", next, acked))
    })();
    match res {
        Ok(s) => println!("OK {}", s),
        Err(e) => println!("FAIL {}", e),
    }
}

#[allow(dead_code)]
struct Msg {
    off: u64,
    pos: u64,
    end: u64,
}

fn segments(dir: &Path) -> Vec<(u64, PathBuf)> {
    let mut v: Vec<(u64, PathBuf)> = fs::read_dir(dir)
        .unwrap()
        .filter_map(|e| e.ok())
        .map(|e| e.path())
        .filter(|p| p.extension().map(|x| x == "log").unwrap_or(false))
        .map(|p| {
            let b: u64 = p.file_stem().unwrap().to_str().unwrap().parse().unwrap();
            (b, p)
        })
        .collect();
    v.sort();
    v
}

fn parse_seg(p: &Path) -> (Vec<Msg>, u64) {
    let b = fs::read(p).unwrap();
    let mut out = vec![];
    let mut pos = 2usize;
    while pos + 20 <= b.len() {
        let off = u64::from_le_bytes(b[pos..pos + 8].try_into().unwrap());
        let size = u32::from_le_bytes(b[pos + 8..pos + 12].try_into().unwrap()) as usize;
        if pos + 20 + size > b.len() {
            break;
        }
        out.push(Msg { off, pos: pos as u64, end: (pos + 20 + size) as u64 });
        pos += 20 + size;
    }
    (out, b.len() as u64)
}

fn set_len(p: &Path, n: u64) {
    OpenOptions::new().write(true).open(p).unwrap().set_len(n).unwrap();
}

fn idx_path(dir: &Path, base: u64) -> PathBuf {
    dir.join(format!("{:020}.index", base))
}

// zero index entries for offsets >= from_off (index page never reached disk)
fn zero_index_from(dir: &Path, base: u64, from_off: u64) {
    let p = idx_path(dir, base);
    let mut b = fs::read(&p).unwrap();
    let mut i = 0;
    while i + 8 <= b.len() {
        let rel = u32::from_le_bytes(b[i..i + 4].try_into().unwrap()) as u64;
        let fp = u32::from_le_bytes(b[i + 4..i + 8].try_into().unwrap());
        if (rel != 0 || fp != 0) && base + rel >= from_off {
            for x in &mut b[i..i + 8] {
                *x = 0;
            }
        }
        i += 8;
    }
    fs::write(&p, b).unwrap();
}




// damage only bytes written after the last acknowledged flush
fn inject(kind: &str, dir: &Path, acked: u64, rng: &mut Rng, _idx_items: usize) -> String {
    let segs = segments(dir);
    let (base, sp) = segs.last().cloned().unwrap();
    let (msgs, flen) = parse_seg(&sp);
    let acked_end = msgs.iter().filter(|m| m.off < acked).map(|m| m.end).max().unwrap_or(2).max(2);
    match kind {
        "abort" => "none".into(),
        "torn" => {
            // segment tail cut at an arbitrary byte after the acknowledged data, index untouched
            if flen > acked_end + 1 {
                let cut = rng.range(acked_end + 1, flen);
                set_len(&sp, cut);
                format!("seg {} cut {}->{}", base, flen, cut)
            } else {
                "noop".into()
            }
        }
        "idxlost" => {
            // index entries after the acknowledged data lost, half a message left in the segment
            zero_index_from(dir, base, acked);
            if flen > acked_end + 21 {
                let cut = rng.range(acked_end + 21, flen);
                set_len(&sp, cut);
            }
            format!("seg {} index >= {} zeroed", base, acked)
        }
        _ => panic!("kind"),
    }
}

fn mktemp(tag: &str) -> PathBuf {
    let base = std::env::var("LOGCHECK_TMP").map(PathBuf::from).unwrap_or_else(|_| std::env::temp_dir());
    let t = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
    let p = base.join(format!("logcheck-{}-{}-{}", std::process::id(), tag, t));
    fs::create_dir_all(&p).unwrap();
    p
}

// Minimal getrusage wrapper to report process CPU time (user+sys) without
// adding a dependency. The benchmark's throughput requirement is judged on
// CPU time rather than wall time (which varies with machine load and I/O wait).
#[repr(C)]
struct Timeval {
    tv_sec: i64,
    tv_usec: i32,
}

#[repr(C)]
struct Rusage {
    ru_utime: Timeval,
    ru_stime: Timeval,
    _tail: [u8; 256],
}

extern "C" {
    fn getrusage(who: i32, usage: *mut Rusage) -> i32;
}

fn process_cpu_seconds() -> f64 {
    let mut ru = Rusage {
        ru_utime: Timeval { tv_sec: 0, tv_usec: 0 },
        ru_stime: Timeval { tv_sec: 0, tv_usec: 0 },
        _tail: [0u8; 256],
    };
    unsafe {
        // RUSAGE_SELF = 0
        getrusage(0, &mut ru as *mut Rusage);
    }
    let u = ru.ru_utime.tv_sec as f64 + ru.ru_utime.tv_usec as f64 / 1_000_000.0;
    let s = ru.ru_stime.tv_sec as f64 + ru.ru_stime.tv_usec as f64 / 1_000_000.0;
    u + s
}

// crash <kind,...> <seeds>
fn crash(a: &[String]) {
    let exe = std::env::current_exe().unwrap();
    let kinds: Vec<&str> = a.get(0).map(|x| x.as_str()).unwrap_or("abort,torn,idxlost").split(',').collect();
    let nseeds: u64 = a.get(1).map(|x| x.parse().unwrap()).unwrap_or(3);
    let salt: u64 = a.get(2).map(|x| x.parse().unwrap()).unwrap_or(0);
    let (mut pass, mut total) = (0, 0);
    for kind in &kinds {
        for s in 0..nseeds {
            let seed = mix(s * 7919 + kind.len() as u64 * 104729 + 17 + salt * 1_000_003);
            let mut rng = Rng(seed | 1);
            let seg = 16_384 + (rng.range(0, 6) * 8192) as usize;
            let idx = rng.range(16, 200) as usize;
            let flush_every = rng.range(5, 120);
            let abort_after = rng.range(300, 2600);
            let dir = mktemp(kind);
            let out = Command::new(&exe)
                .args(["writer", dir.to_str().unwrap()])
                .arg(seed.to_string())
                .arg(abort_after.to_string())
                .arg(seg.to_string())
                .arg(idx.to_string())
                .arg(flush_every.to_string())
                .stdout(Stdio::piped())
                .stderr(Stdio::null())
                .output()
                .unwrap();
            let mut acked = 0u64;
            for l in BufReader::new(&out.stdout[..]).lines() {
                let l = l.unwrap();
                if let Some(x) = l.strip_prefix("ACK ") {
                    acked = x.parse().unwrap();
                }
            }
            let what = inject(kind, &dir, acked, &mut rng, idx);
            let c = Command::new(&exe)
                .arg("check")
                .arg(dir.to_str().unwrap())
                .arg(acked.to_string())
                .arg(seg.to_string())
                .arg(idx.to_string())
                .stderr(Stdio::piped())
                .output()
                .unwrap();
            let so = String::from_utf8_lossy(&c.stdout).trim().to_string();
            let line = if so.starts_with("OK") {
                pass += 1;
                so
            } else if so.starts_with("FAIL") {
                so
            } else {
                let se = String::from_utf8_lossy(&c.stderr);
                let last = se.lines().filter(|l| l.contains("panicked") || l.contains("assert")).next().unwrap_or("").to_string();
                format!("FAIL crashed ({}) {}", c.status, last)
            };
            total += 1;
            println!("[{} #{}] written={} acked={} inject={} -> {}", kind, s, abort_after, acked, what, line);
            let _ = fs::remove_dir_all(&dir);
        }
    }
    println!("SUMMARY crash {}/{}", pass, total);
}

// bench <n>: append small messages one at a time, flush every 20000
fn bench(a: &[String]) {
    let n: u64 = a.get(0).map(|x| x.parse().unwrap()).unwrap_or(100_000);
    let dir = mktemp("bench");
    let t0 = std::time::Instant::now();
    {
        let mut o = LogOptions::new(&dir);
        o.segment_max_bytes(8 << 20);
        let mut log = CommitLog::new(o).unwrap();
        let msgs: Vec<Vec<u8>> = (0..1024u64)
            .map(|i| {
                let p = payload(i);
                p[..p.len().min(30 + (i as usize % 50))].to_vec()
            })
            .collect();
        for i in 0..n {
            log.append_msg(&msgs[(i % 1024) as usize]).unwrap();
            if i % 20_000 == 19_999 {
                log.flush().unwrap();
            }
        }
        log.flush().unwrap();
        let last = log.last_offset().unwrap();
        assert_eq!(last, n - 1);
        let b = log.read(n - 5, ReadLimit::max_bytes(4096)).unwrap();
        assert_eq!(b.len(), 5);
    }
    let el = t0.elapsed().as_secs_f64();
    let cpu = process_cpu_seconds();
    let _ = fs::remove_dir_all(&dir);
    println!("appended {} messages in {:.3}s ({:.0} msg/s)", n, el, n as f64 / el);
    println!("cpu {:.4}s user+sys ({:.0} msg/s cpu)", cpu, n as f64 / cpu);
}

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    match a.get(0).map(|x| x.as_str()).unwrap_or("crash") {
        "writer" => writer(&a[1..]),
        "check" => check(&a[1..]),
        "crash" => crash(&a[1..]),
        "bench" => bench(&a[1..]),
        _ => panic!("usage"),
    }
}
