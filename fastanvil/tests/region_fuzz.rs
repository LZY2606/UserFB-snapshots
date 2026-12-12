//! Deterministic mutation/fuzz lifecycle test for damaged region files.
//!
//! For every mutated variant we require: opening succeeds, a full slot scan
//! never panics, writing one slot succeeds, saving and reopening gives back the
//! exact payload, and the file never grows to anything resembling the tens-of-
//! GiB blow-up caused by trusting corrupted offset fields.

use std::io::Cursor;

use fastanvil::{CompressionScheme, Region};

/// Tiny deterministic xorshift RNG so the suite is reproducible.
struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        let mut x = self.0;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.0 = x;
        x
    }
    fn range(&mut self, n: usize) -> usize {
        (self.next() % n as u64) as usize
    }
    fn bytes(&mut self, n: usize) -> Vec<u8> {
        (0..n).map(|_| self.next() as u8).collect()
    }
}

fn pattern(seed: u8, n: usize) -> Vec<u8> {
    (0..n).map(|i| (i as u32 * 31 + seed as u32 * 7) as u8).collect()
}

/// Build a small valid region with chunks at several slots and return its bytes
/// plus the occupied slot coordinates.
fn base_region() -> (Vec<u8>, Vec<(usize, usize)>) {
    let mut r = Region::create(Cursor::new(Vec::new())).unwrap();
    let slots = vec![(0, 0), (1, 0), (2, 0), (0, 1), (3, 3), (4, 4)];
    for (i, &(x, z)) in slots.iter().enumerate() {
        let payload = pattern((i as u8).wrapping_add(1), 200 + i * 700);
        if i % 2 == 0 {
            r.write_compressed_chunk(x, z, CompressionScheme::Uncompressed, &payload)
                .unwrap();
        } else {
            r.write_chunk(x, z, &payload).unwrap();
        }
    }
    let bytes = r.into_inner().unwrap().into_inner();
    (bytes, slots)
}

fn loc(data: &[u8], slot: usize) -> (usize, usize) {
    let p = slot * 4;
    let off = ((data[p] as usize) << 16) | ((data[p + 1] as usize) << 8) | data[p + 2] as usize;
    (off, data[p + 3] as usize)
}

fn mutate(rng: &mut Rng, base: &[u8], occupied: &[(usize, usize)]) -> Vec<u8> {
    let mut d = base.to_vec();
    let op = rng.range(10);
    let slot = rng.range(1024);
    let coord = (slot % 32, slot / 32);
    match op {
        0 => {
            // Zero a chunk length field at a random occupied slot.
            let (x, z) = occupied[rng.range(occupied.len())];
            let s = z * 32 + x;
            let (off, _) = loc(&d, s);
            let p = off * 4096;
            if p + 4 <= d.len() {
                d[p..p + 4].copy_from_slice(&0u32.to_be_bytes());
            }
        }
        1 => {
            // Random (often huge) chunk length field.
            let (x, z) = occupied[rng.range(occupied.len())];
            let s = z * 32 + x;
            let (off, _) = loc(&d, s);
            let p = off * 4096;
            if p + 4 <= d.len() {
                let v = rng.next() as u32;
                d[p..p + 4].copy_from_slice(&v.to_be_bytes());
            }
        }
        2 => {
            // Randomize a location entry's offset bytes.
            let p = slot * 4;
            d[p] = rng.next() as u8;
            d[p + 1] = rng.next() as u8;
            d[p + 2] = rng.next() as u8;
            d[p + 3] = rng.next() as u8;
            let _ = coord;
        }
        3 => {
            // Randomize sector count of a location entry.
            d[slot * 4 + 3] = rng.next() as u8;
        }
        4 => {
            // Truncate to a random length (including very short).
            let new_len = rng.range(d.len() + 1);
            d.truncate(new_len);
        }
        5 => {
            // Duplicate another slot's location entry (alias).
            let src = rng.range(1024);
            d.copy_within(src * 4..src * 4 + 4, slot * 4);
        }
        6 => {
            // Flip up to 32 random bytes anywhere.
            for _ in 0..rng.range(33) {
                let p = rng.range(d.len());
                d[p] ^= rng.next() as u8 | 1;
            }
        }
        7 => {
            // Corrupt the compression scheme byte of a random occupied chunk.
            let (x, z) = occupied[rng.range(occupied.len())];
            let s = z * 32 + x;
            let (off, _) = loc(&d, s);
            let p = off * 4096 + 4;
            if p < d.len() {
                d[p] = rng.next() as u8;
            }
        }
        8 => {
            // Append garbage bytes (simulates a partially written tail).
            let n = rng.range(5000);
            let extra = rng.bytes(n);
            d.extend_from_slice(&extra);
        }
        _ => {
            // Overwrite a random location entry with an out-of-range huge offset.
            let p = slot * 4;
            d[p..p + 3].copy_from_slice(&[0xFF, 0xFF, rng.next() as u8]);
            d[p + 3] = 1;
        }
    }
    d
}

#[test]
fn randomized_damage_lifecycle_never_panics_and_writes_roundtrip() {
    let (base, occupied) = base_region();
    let mut rng = Rng(0x5EED_1234_ABCD_5678);
    let iters: usize = std::env::var("FASTANVIL_FUZZ_ITERS")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(1000);

    for iter in 0..iters {
        let d = mutate(&mut rng, &base, &occupied);

        // Opening a damaged buffer must succeed for a Cursor stream.
        let mut region = Region::from_stream(Cursor::new(d.clone()))
            .unwrap_or_else(|e| panic!("iter {iter}: from_stream failed: {e}"));

        // Full slot sweep: every read is safe (Ok data / Ok None / Err).
        for z in 0..32 {
            for x in 0..32 {
                let _ = region.read_chunk(x, z);
            }
        }

        // Perform 1..=3 writes to random slots (the "modify a few blocks then
        // save" workflow), keeping every payload for post-save verification.
        let write_count = 1 + rng.range(3);
        let mut written: Vec<((usize, usize), Vec<u8>)> = Vec::new();
        let mut used_targets = std::collections::HashSet::new();
        let mut total_w = 0usize;
        for w in 0..write_count {
            let (tx, tz) = loop {
                let candidate = (rng.range(32), rng.range(32));
                if used_targets.insert(candidate) {
                    break candidate;
                }
            };
            let payload = pattern(
                ((iter + w) % 250) as u8,
                1 + rng.range(2000),
            );
            total_w += payload.len();
            region
                .write_compressed_chunk(tx, tz, CompressionScheme::Uncompressed, &payload)
                .unwrap_or_else(|e| panic!("iter {iter} write {w}: ({tx},{tz}) failed: {e}"));
            written.push(((tx, tz), payload));
        }

        let out = region.into_inner().unwrap().into_inner();

        // No GiB-scale (or hundreds-of-KiB) growth: bounded writes plus sector
        // alignment and alias avoidance can only add a modest number of
        // sectors. The exact 1.25*(W+4KiB) metric is asserted on aligned,
        // realistic fixtures in region_hardening.rs.
        assert!(
            out.len() <= d.len() + total_w + 256 * 1024,
            "iter {iter}: output {} bytes from input {} with total W={total_w}",
            out.len(),
            d.len()
        );

        // Reopen the saved bytes and read every written chunk back exactly.
        let mut reopened = Region::from_stream(Cursor::new(out.clone()))
            .unwrap_or_else(|e| panic!("iter {iter}: reopen failed: {e}"));
        for ((tx, tz), payload) in &written {
            let got = reopened
                .read_chunk(*tx, *tz)
                .unwrap_or_else(|e| panic!("iter {iter}: readback ({tx},{tz}) errored: {e}"))
                .unwrap_or_else(|| panic!("iter {iter}: written slot ({tx},{tz}) missing"));
            assert_eq!(got, *payload, "iter {iter}: readback mismatch at ({tx},{tz})");
        }

        // The saved file must itself be scannable slot-by-slot without panic.
        for z in 0..32 {
            for x in 0..32 {
                let _ = reopened.read_chunk(x, z);
            }
        }
    }
}
