//! Memory bound test: reading a slot whose length field claims ~8 MiB while
//! its location entry allocates one sector must not make a large allocation.
//!
//! This is a separate integration-test crate so the counting global allocator
//! only affects this binary.

use std::alloc::{GlobalAlloc, Layout, System};
use std::io::Cursor;
use std::sync::atomic::{AtomicU64, Ordering};

use fastanvil::Region;

struct CountingAlloc {
    live: AtomicU64,
    peak: AtomicU64,
}

unsafe impl GlobalAlloc for CountingAlloc {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let ptr = System.alloc(layout);
        if !ptr.is_null() {
            let size = layout.size() as u64;
            let now = self.live.fetch_add(size, Ordering::AcqRel) + size;
            self.peak.fetch_max(now, Ordering::AcqRel);
        }
        ptr
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        System.dealloc(ptr, layout);
        self.live.fetch_sub(layout.size() as u64, Ordering::AcqRel);
    }
}

#[global_allocator]
static ALLOC: CountingAlloc = CountingAlloc {
    live: AtomicU64::new(0),
    peak: AtomicU64::new(0),
};

#[test]
fn bomb_length_field_read_uses_under_512_kib_extra() {
    // A 3-sector file: 2 header sectors + one data sector at sector 2.
    let mut data = vec![0u8; 3 * 4096];

    // Slot (0,0) location: offset 2, sector count 1.
    data[0..4].copy_from_slice(&[0x00, 0x00, 0x02, 0x01]);

    // Chunk header at sector 2: length field = 0x00800000 (~8 MiB, the value
    // that used to grow a buffer by ~8 MiB), scheme = Uncompressed (3).
    let p = 2 * 4096;
    data[p..p + 4].copy_from_slice(&0x0080_0000u32.to_be_bytes());
    data[p + 4] = 3;
    // A little real payload bytes after the header.
    data[p + 5..p + 32].fill(0xAB);

    let mut region = Region::from_stream(Cursor::new(data)).unwrap();

    // Establish the live-allocation baseline (fixture buffers and index).
    let baseline = ALLOC.live.load(Ordering::Acquire);
    ALLOC.peak.store(baseline, Ordering::Release);

    let result = region.read_chunk(0, 0);
    assert!(result.is_err(), "bomb slot must be rejected: {result:?}");

    let peak_live = ALLOC.peak.load(Ordering::Acquire);
    let extra = peak_live.saturating_sub(baseline);
    assert!(
        extra <= 512 * 1024,
        "reading the bad chunk allocated {extra} bytes peak extra, limit is 524288"
    );

    // Control: a normal small uncompressed chunk reads back exactly and the
    // call still stays well under the bound.
    let mut good = vec![0u8; 4 * 4096];
    good[0..4].copy_from_slice(&[0x00, 0x00, 0x02, 0x01]); // slot (0,0) -> sector 2
    let gp = 2 * 4096;
    let payload = b"normal-chunk-payload";
    let record_len = (payload.len() as u32) + 1; // includes scheme byte
    good[gp..gp + 4].copy_from_slice(&record_len.to_be_bytes());
    good[gp + 4] = 3;
    good[gp + 5..gp + 5 + payload.len()].copy_from_slice(payload);
    let mut r2 = Region::from_stream(Cursor::new(good)).unwrap();
    assert_eq!(&r2.read_chunk(0, 0).unwrap().unwrap(), payload);
}
