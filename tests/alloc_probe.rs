//! Allocation-budget regression test: parsing bulk binary replies
//! that trickle in over a slow link must stay within 2 allocations
//! and 1.6x the decoded byte count per packet on average.
use gdb_protocol::parser::Parser;
use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicU64, Ordering::Relaxed};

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

fn parse_in_pieces(data: &[u8], piece: usize) -> Vec<gdb_protocol::packet::UncheckedPacket> {
    let mut parser = Parser::default();
    let mut out = Vec::new();
    for chunk in data.chunks(piece) {
        let mut off = 0;
        while off < chunk.len() {
            let (n, p) = parser.feed(&chunk[off..]).expect("feed");
            off += n;
            out.extend(p);
        }
    }
    out
}

#[test]
fn bulk_replies_stay_within_allocation_budget() {
    let data = std::fs::read(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/examples/captures/qemu-bulk-read.rsp"
    ))
    .unwrap();

    // one packet at a time over a trickling link, like a serial line
    for piece in [1usize, 3, 64] {
        let (a0, b0) = (ALLOCS.load(Relaxed), BYTES.load(Relaxed));
        let packets = parse_in_pieces(&data, piece);
        let (a1, b1) = (ALLOCS.load(Relaxed), BYTES.load(Relaxed));

        let decoded: usize = packets.iter().map(|p| p.data.len()).sum();
        let allocs = a1 - a0;
        let bytes = b1 - b0;
        assert!(
            allocs <= 2 * packets.len() as u64,
            "{}-byte pieces: {} allocations for {} packets",
            piece, allocs, packets.len()
        );
        assert!(
            bytes * 5 <= decoded as u64 * 8,
            "{}-byte pieces: {} bytes allocated for {} decoded",
            piece, bytes, decoded
        );
    }
}
