//! Replay recorded stub -> client byte streams through the parser.
//!
//! ```text
//! cargo run --release --example replay [capture.rsp ...]
//! ```
//!
//! With no arguments every file in `examples/captures/` is replayed.  For each
//! capture it prints what `GdbServer` would acknowledge, and replays the same
//! bytes again in small pieces (as a serial line or a busy socket delivers
//! them) to compare the result with the one-shot replay.
use gdb_protocol::{io::GdbServer, packet::UncheckedPacket, parser::Parser};
use std::{
    alloc::{GlobalAlloc, Layout, System},
    env, fs,
    io::{self, BufRead, Read},
    panic::{self, AssertUnwindSafe},
    path::PathBuf,
    sync::atomic::{AtomicU64, Ordering::Relaxed},
};

struct Counting;
static ALLOCS: AtomicU64 = AtomicU64::new(0);
static BYTES: AtomicU64 = AtomicU64::new(0);
unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        ALLOCS.fetch_add(1, Relaxed);
        BYTES.fetch_add(l.size() as u64, Relaxed);
        System.alloc(l)
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        System.dealloc(p, l)
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
        ALLOCS.fetch_add(1, Relaxed);
        BYTES.fetch_add(n as u64, Relaxed);
        System.realloc(p, l, n)
    }
}
#[global_allocator]
static GLOBAL: Counting = Counting;

/// A reader that hands out at most `piece` bytes per `fill_buf`.
struct Trickle<'a> {
    data: &'a [u8],
    piece: usize,
}
impl Read for Trickle<'_> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let n = self.fill_buf()?.len().min(buf.len());
        buf[..n].copy_from_slice(&self.data[..n]);
        self.consume(n);
        Ok(n)
    }
}
impl BufRead for Trickle<'_> {
    fn fill_buf(&mut self) -> io::Result<&[u8]> {
        Ok(&self.data[..self.piece.min(self.data.len())])
    }
    fn consume(&mut self, n: usize) {
        self.data = &self.data[n..];
    }
}

fn parse_in_pieces(data: &[u8], piece: usize) -> Vec<(UncheckedPacket, bool)> {
    let mut parser = Parser::default();
    let mut out = Vec::new();
    for chunk in data.chunks(piece) {
        let mut off = 0;
        while off < chunk.len() {
            let (n, p) = parser.feed(&chunk[off..]).expect("feed");
            off += n;
            if let Some(p) = p {
                // GDB verifies the checksum of the packet as it
                // appeared on the wire, before decoding.
                let valid = p
                    .expected_checksum()
                    .map_or(false, |expected| expected == parser.wire_checksum());
                out.push((p, valid));
            }
        }
    }
    out
}

fn main() {
    let mut files: Vec<PathBuf> = env::args().skip(1).map(PathBuf::from).collect();
    if files.is_empty() {
        let dir = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("examples/captures");
        files = fs::read_dir(dir).unwrap().map(|e| e.unwrap().path()).filter(|p| p.extension().map_or(false, |e| e == "rsp")).collect();
        files.sort();
    }
    panic::set_hook(Box::new(|info| eprintln!("    panic: {}", info)));
    for f in files {
        let data = fs::read(&f).unwrap();
        println!("== {} ({} bytes)", f.display(), data.len());

        let mut input: &[u8] = &data;
        let mut server = GdbServer::new(&mut input, Vec::new());
        let mut delivered = 0;
        while let Ok(Some(_)) = server.next_packet() {
            delivered += 1;
        }
        let acks = String::from_utf8_lossy(&server.writer).into_owned();
        println!("  server: delivered {} packets, acks sent: {}", delivered, acks);

        let (a0, b0) = (ALLOCS.load(Relaxed), BYTES.load(Relaxed));
        let whole = parse_in_pieces(&data, data.len().max(1));
        let (a1, b1) = (ALLOCS.load(Relaxed), BYTES.load(Relaxed));
        let decoded: usize = whole.iter().map(|p| p.0.data.len()).sum();
        let valid = whole.iter().filter(|p| p.1).count();
        println!(
            "  one-shot: {} packets ({} valid), {} decoded bytes, {} allocations / {} bytes allocated",
            whole.len(), valid, decoded, a1 - a0, b1 - b0
        );

        for piece in [1usize, 3, 64] {
            let (a0, b0) = (ALLOCS.load(Relaxed), BYTES.load(Relaxed));
            match panic::catch_unwind(AssertUnwindSafe(|| parse_in_pieces(&data, piece))) {
                Ok(pk) => {
                    let (a1, b1) = (ALLOCS.load(Relaxed), BYTES.load(Relaxed));
                    println!(
                        "  {:>2}-byte pieces: {} packets, same as one-shot: {}, {} allocations / {} bytes allocated",
                        piece, pk.len(), pk == whole, a1 - a0, b1 - b0
                    );
                }
                Err(_) => println!("  {:>2}-byte pieces: parser panicked", piece),
            }
        }
        let mut server = GdbServer::new(Trickle { data: &data, piece: 2 }, Vec::new());
        let r = panic::catch_unwind(AssertUnwindSafe(|| {
            let mut n = 0;
            while let Ok(Some(_)) = server.next_packet() {
                n += 1;
            }
            n
        }));
        match r {
            Ok(n) => println!("  server over 2-byte reads: delivered {} packets", n),
            Err(_) => println!("  server over 2-byte reads: panicked"),
        }
    }
}
