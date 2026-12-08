//! Replays archives collected from the upload service against the in-tree
//! `tar` crate, the same way the service consumes them: walk every entry,
//! look at its path/link/pax metadata and read the whole body.
//!
//!   cargo run --release -- samples/*.tar    # one child process per file
//!   cargo run --release -- --sparse 6000    # time a GNU sparse file with N data segments
//!
//! The service runs with a per-allocation cap, mirrored here: any single
//! allocation above 64 MiB aborts the child (reported as OVER_BUDGET).

use std::alloc::{GlobalAlloc, Layout, System};
use std::io::{self, Cursor, Read};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

const ALLOC_LIMIT: usize = 64 << 20;
struct Capped;
unsafe impl GlobalAlloc for Capped {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        cap(l.size());
        System.alloc(l)
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        System.dealloc(p, l)
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
        cap(n);
        System.realloc(p, l, n)
    }
}
fn cap(n: usize) {
    if n > ALLOC_LIMIT {
        eprintln!("OVER_BUDGET: single allocation of {} bytes", n);
        std::process::exit(77);
    }
}
#[global_allocator]
static A: Capped = Capped;

fn walk<R: Read>(r: R) -> io::Result<u64> {
    let mut ar = tar::Archive::new(r);
    let mut n = 0;
    let mut buf = vec![0u8; 64 * 1024];
    for e in ar.entries()? {
        let mut e = e?;
        n += 1;
        let _ = e.path()?;
        let _ = e.link_name_bytes();
        if let Some(p) = e.pax_extensions()? {
            for r in p.flatten() {
                let _ = r.value_bytes();
            }
        }
        while e.read(&mut buf)? != 0 {}
    }
    Ok(n)
}

fn child(path: &str) {
    let data = std::fs::read(path).expect("read");
    match walk(Cursor::new(data)) {
        Ok(n) => println!("ok ({} entries)", n),
        Err(e) => println!("error: {}", e),
    }
}

fn sparse_archive(nseg: u64) -> Vec<u8> {
    fn hdr(name: &str, size: u64, typ: u8) -> tar::Header {
        let mut h = tar::Header::new_gnu();
        h.set_path(name).unwrap();
        h.set_size(size);
        h.set_mode(0o644);
        h.set_entry_type(tar::EntryType::new(typ));
        h
    }
    let (hole, blk) = (4096u64, 512u64);
    let mut blocks = Vec::new();
    let mut off = 0;
    for _ in 0..nseg {
        off += hole;
        blocks.push((off, blk));
        off += blk;
    }
    let real = off + hole;
    blocks.push((real, 0));
    let mut h = hdr("disk.img", nseg * blk, b'S');
    {
        let g = h.as_gnu_mut().unwrap();
        for (i, (o, l)) in blocks.iter().take(4).enumerate() {
            g.sparse[i].set_offset(*o);
            g.sparse[i].set_length(*l);
        }
        g.set_real_size(real);
        g.set_is_extended(blocks.len() > 4);
    }
    h.set_cksum();
    let mut out = h.as_bytes().to_vec();
    let mut rest = &blocks[blocks.len().min(4)..];
    while !rest.is_empty() {
        let (chunk, tail) = rest.split_at(rest.len().min(21));
        let mut ext = tar::GnuExtSparseHeader::new();
        for (i, (o, l)) in chunk.iter().enumerate() {
            ext.sparse[i].set_offset(*o);
            ext.sparse[i].set_length(*l);
        }
        ext.set_is_extended(!tail.is_empty());
        out.extend_from_slice(ext.as_bytes());
        rest = tail;
    }
    out.extend((0..nseg * blk).map(|i| (i * 7 % 251) as u8));
    out.extend(std::iter::repeat(0).take(1024));
    out
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.first().map(|s| s.as_str()) == Some("--child") {
        return child(&args[1]);
    }
    if args.first().map(|s| s.as_str()) == Some("--sparse") {
        let n: u64 = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(6000);
        let data = sparse_archive(n);
        let t = Instant::now();
        walk(Cursor::new(&data[..])).unwrap();
        println!(
            "sparse file with {} segments ({} KiB archive): read in {:.1} ms",
            n,
            data.len() / 1024,
            t.elapsed().as_secs_f64() * 1e3
        );
        return;
    }
    let me = std::env::current_exe().unwrap();
    for path in &args {
        let mut c = Command::new(&me)
            .args(["--child", path])
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .unwrap();
        let start = Instant::now();
        let status = loop {
            if let Some(s) = c.try_wait().unwrap() {
                break Some(s);
            }
            if start.elapsed() > Duration::from_secs(5) {
                let _ = c.kill();
                let _ = c.wait();
                break None;
            }
            std::thread::sleep(Duration::from_millis(20));
        };
        let out = c.wait_with_output().unwrap();
        let stdout = String::from_utf8_lossy(&out.stdout);
        let stderr = String::from_utf8_lossy(&out.stderr);
        let last_err = stderr.lines().find(|l| l.contains("panicked") || l.contains("OVER_BUDGET"));
        let verdict = match status {
            None => "TIMEOUT (killed after 5s)".to_string(),
            Some(s) if s.success() => stdout.trim().to_string(),
            Some(s) => format!("{} {}", s, last_err.unwrap_or("")),
        };
        println!("{:<28} {}", path.rsplit('/').next().unwrap(), verdict);
    }
}
