//! Regression tests for robust handling of damaged .mca region files.
//!
//! These exercise the public API only and mirror the failure modes described
//! when scanning real-world damaged archives: zeroed/oversized length fields,
//! truncated tails, aliased/duplicate location entries, out-of-range offsets,
//! zero-sector entries, unknown compression schemes, and repeated writes that
//! used to blow the logical file size up to tens of GiB.

use std::collections::HashMap;
use std::fs::{File, OpenOptions};
use std::io::{Cursor, Seek};
use std::path::PathBuf;
use std::sync::atomic::{AtomicU64, Ordering};

use fastanvil::{CompressionScheme, Error, Region};

static COUNTER: AtomicU64 = AtomicU64::new(0);

fn temp_path(tag: &str) -> PathBuf {
    let n = COUNTER.fetch_add(1, Ordering::Relaxed);
    let pid = std::process::id();
    let mut p = std::env::temp_dir();
    p.push(format!("fastanvil-hardening-{pid}-{tag}-{n}.mca"));
    p
}

fn write_temp(bytes: &[u8], tag: &str) -> PathBuf {
    let p = temp_path(tag);
    std::fs::write(&p, bytes).unwrap();
    p
}

fn cleanup(p: &PathBuf) {
    let _ = std::fs::remove_file(p);
}

/// Exact save pattern used by the region-check operator tool: write through the
/// Region, recover the File via into_inner, and truncate to the reported position.
fn save_file<F>(path: &std::path::Path, op: F) -> fastanvil::Result<u64>
where
    F: FnOnce(&mut Region<File>) -> fastanvil::Result<()>,
{
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .open(path)
        .unwrap();
    let mut region = Region::from_stream(file)?;
    op(&mut region)?;
    let mut file = region.into_inner().unwrap();
    let len = file.stream_position().unwrap();
    file.set_len(len).unwrap();
    Ok(len)
}

fn file_len(path: &std::path::Path) -> u64 {
    std::fs::metadata(path).unwrap().len()
}

// ---- raw mca helpers (test-only fixture mutation) -------------------------

fn loc_fields(data: &[u8], x: usize, z: usize) -> (u64, u64) {
    let i = z * 32 + x;
    let e = &data[i * 4..i * 4 + 4];
    let off = ((e[0] as u64) << 16) | ((e[1] as u64) << 8) | (e[2] as u64);
    (off, e[3] as u64)
}

fn set_loc(data: &mut [u8], x: usize, z: usize, offset: u64, sectors: u8) {
    let i = z * 32 + x;
    let p = i * 4;
    data[p] = ((offset >> 16) & 0xff) as u8;
    data[p + 1] = ((offset >> 8) & 0xff) as u8;
    data[p + 2] = (offset & 0xff) as u8;
    data[p + 3] = sectors;
}

fn set_chunk_length(data: &mut [u8], x: usize, z: usize, len_field: u32) {
    let (off, _) = loc_fields(data, x, z);
    let p = (off * 4096) as usize;
    data[p..p + 4].copy_from_slice(&len_field.to_be_bytes());
}

fn chunk_start(data: &[u8], x: usize, z: usize) -> usize {
    let (off, _) = loc_fields(data, x, z);
    (off * 4096) as usize
}

fn pattern(seed: u8, n: usize) -> Vec<u8> {
    (0..n).map(|i| (i as u32 * 31 + seed as u32 * 7) as u8).collect()
}

/// Build a known-good dense-ish region through the library itself, returning
/// the saved bytes and the exact decompressed payload stored at each slot.
fn build_base() -> (Vec<u8>, HashMap<(usize, usize), Vec<u8>>) {
    let mut r = Region::create(Cursor::new(Vec::new())).unwrap();
    let mut expected = HashMap::new();

    let a = pattern(1, 1500); // 1 sector uncompressed
    r.write_compressed_chunk(0, 0, CompressionScheme::Uncompressed, &a)
        .unwrap();
    expected.insert((0, 0), a);

    let b = pattern(2, 5000); // 2 sectors uncompressed
    r.write_compressed_chunk(1, 0, CompressionScheme::Uncompressed, &b)
        .unwrap();
    expected.insert((1, 0), b);

    let c = b"small-chunk-payload-C".to_vec();
    r.write_compressed_chunk(2, 0, CompressionScheme::Uncompressed, &c)
        .unwrap();
    expected.insert((2, 0), c);

    let d = pattern(4, 3000);
    r.write_compressed_chunk(0, 1, CompressionScheme::Uncompressed, &d)
        .unwrap();
    expected.insert((0, 1), d);

    let e = pattern(5, 700);
    r.write_compressed_chunk(3, 3, CompressionScheme::Uncompressed, &e)
        .unwrap();
    expected.insert((3, 3), e);

    // one real zlib-written chunk; read_chunk returns the uncompressed bytes.
    let f = pattern(6, 2000);
    r.write_chunk(4, 4, &f).unwrap();
    expected.insert((4, 4), f);

    let cur = r.into_inner().unwrap();
    let bytes = cur.into_inner();
    assert_eq!(bytes.len() % 4096, 0);
    (bytes, expected)
}

fn assert_base_readable(data: &[u8], expected: &HashMap<(usize, usize), Vec<u8>>) {
    let mut r = Region::from_stream(Cursor::new(data.to_vec())).unwrap();
    let mut found = 0;
    for z in 0..32 {
        for x in 0..32 {
            match r.read_chunk(x, z) {
                Ok(Some(got)) => {
                    found += 1;
                    if let Some(want) = expected.get(&(x, z)) {
                        assert_eq!(&got, want, "good chunk ({x},{z}) changed");
                    }
                }
                Ok(None) => {}
                Err(e) => panic!("good slot ({x},{z}) must read, got {e}"),
            }
        }
    }
    assert_eq!(found, expected.len());
}

/// Run every slot through an iterator-style scan; the library must never
/// panic. Returns the number of chunks yielded as `Ok`; per-slot errors are
/// expected for corrupted slots and asserted by the callers.
fn scan_all_no_panic(data: &[u8]) -> usize {
    let mut r = Region::from_stream(Cursor::new(data.to_vec())).unwrap();
    let mut ok = 0;
    for item in r.iter() {
        if item.is_ok() {
            ok += 1;
        }
    }
    ok
}

// ---- tests ----------------------------------------------------------------

#[test]
fn base_fixture_roundtrips() {
    let (bytes, expected) = build_base();
    assert_base_readable(&bytes, &expected);
    assert_eq!(scan_all_no_panic(&bytes), expected.len());
}

/// The exact shipped sample must scan without panic and keep its two good
/// chunks byte-identical (compared against the Python-independent structural
/// expectations: decompressed lengths and stable prefixes).
#[test]
fn shipped_damaged_sample_scans_and_preserves_good_chunks() {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../region-check/samples/damaged.mca");
    let data = std::fs::read(&path).unwrap();
    let mut r = Region::from_stream(Cursor::new(data)).unwrap();

    let c00 = r.read_chunk(0, 0).unwrap().unwrap();
    assert_eq!(c00.len(), 23636);
    assert!(c00.starts_with(&[0x0a])); // NBT TAG_Compound-ish first byte

    let c20 = r.read_chunk(2, 0).unwrap().unwrap();
    assert_eq!(c20.len(), 46240);

    // zeroed length field used to panic with "attempt to subtract with overflow".
    let e10 = r.read_chunk(1, 0);
    assert!(matches!(e10, Err(Error::IO(_))), "got {e10:?}");

    // slot 3 aliases slot 2's offset: it must not return slot 2's bytes.
    let e30 = r.read_chunk(3, 0);
    assert!(e30.is_err(), "alias slot must error, got {e30:?}");

    // good chunks still readable after touching the bad ones.
    assert_eq!(r.read_chunk(0, 0).unwrap().unwrap().len(), 23636);
    assert_eq!(r.read_chunk(2, 0).unwrap().unwrap().len(), 46240);
}

#[test]
fn zeroed_length_field_is_error_not_panic_and_others_stay_byte_identical() {
    let (base, expected) = build_base();
    let mut d = base.clone();
    // Corrupt the length field of the (2,0) chunk (a small good chunk).
    let p = chunk_start(&d, 2, 0);
    d[p..p + 4].copy_from_slice(&0u32.to_be_bytes());

    let mut r = Region::from_stream(Cursor::new(d.clone())).unwrap();
    assert!(matches!(r.read_chunk(2, 0), Err(_)));
    // All other expected chunks are untouched and byte-identical.
    for (&(x, z), want) in &expected {
        if (x, z) == (2, 0) {
            continue;
        }
        let got = r.read_chunk(x, z).unwrap().unwrap();
        assert_eq!(&got, want, "slot ({x},{z})");
    }
    // Full scan of all 1024 slots returns, no panic.
    drop(r);
    assert_eq!(scan_all_no_panic(&d), expected.len() - 1);
}

#[test]
fn oversized_length_field_is_rejected_without_giant_allocation() {
    let (base, expected) = build_base();
    let mut d = base.clone();
    // Claim ~8 MiB for the (2,0) record while its location says 1 sector.
    set_chunk_length(&mut d, 2, 0, 0x0080_0000);

    let mut r = Region::from_stream(Cursor::new(d)).unwrap();
    let res = r.read_chunk(2, 0);
    assert!(res.is_err(), "huge length must be rejected: {res:?}");
    for (&(x, z), want) in &expected {
        if (x, z) == (2, 0) {
            continue;
        }
        assert_eq!(&r.read_chunk(x, z).unwrap().unwrap(), want);
    }
}

#[test]
fn truncated_tail_chunk_errors_and_does_not_return_partial_data() {
    let (base, expected) = build_base();
    // Truncate inside the last-written chunk's (4,4) record: keep only its
    // 5-byte header plus a few payload bytes, so the declared length cannot
    // be satisfied. Cutting trailing sector padding would leave the chunk
    // fully readable and is not the corruption under test.
    let rec_start = chunk_start(&base, 4, 4);
    let d = base[..rec_start + 8].to_vec();
    let mut r = Region::from_stream(Cursor::new(d.clone())).unwrap();
    let tail = r.read_chunk(4, 4);
    assert!(tail.is_err() || matches!(tail, Ok(None)));
    // Earlier chunks survive byte-for-byte.
    for (&(x, z), want) in &expected {
        if (x, z) == (4, 4) {
            continue;
        }
        let got = r.read_chunk(x, z);
        assert!(got.is_ok(), "earlier slot ({x},{z}) should read: {got:?}");
        assert_eq!(&got.unwrap().unwrap(), want);
    }
    drop(r);
    scan_all_no_panic(&d);
}

#[test]
fn aliased_duplicate_offset_keeps_owner_and_rejects_alias() {
    let (base, expected) = build_base();
    let mut d = base.clone();
    // Point an empty-ish slot (30,30) at the same sector as (0,0).
    let (owner_off, owner_cnt) = loc_fields(&d, 0, 0);
    set_loc(&mut d, 30, 30, owner_off, owner_cnt as u8);

    let mut r = Region::from_stream(Cursor::new(d.clone())).unwrap();
    // Owner (0,0) still returns its own payload.
    assert_eq!(r.read_chunk(0, 0).unwrap().unwrap(), expected[&(0, 0)]);
    // Alias slot must not return the owner's data.
    assert!(r.read_chunk(30, 30).is_err());
    // Everything else good.
    for (&(x, z), want) in &expected {
        assert_eq!(&r.read_chunk(x, z).unwrap().unwrap(), want);
    }
}

#[test]
fn huge_garbage_offset_does_not_create_giant_file_and_writes_succeed() {
    let (base, expected) = build_base();
    let path = write_temp(&base, "huge-offset");

    // Corrupt one slot's offset to the 24-bit maximum (~64 GiB sector address).
    let mut d = std::fs::read(&path).unwrap();
    set_loc(&mut d, 10, 10, 0x00FF_FFFF, 1);
    std::fs::write(&path, &d).unwrap();

    // Three writes on one Region: the garbage slot, a fresh slot, and an update
    // of a good slot -- this sequence used to grow the file to ~64 GiB.
    let new_bad = b"fixed-the-garbage-offset-slot".to_vec();
    let new_fresh = pattern(9, 1234);
    let new_good = pattern(10, 800);
    let len = save_file(&path, |r| {
        r.write_compressed_chunk(10, 10, CompressionScheme::Uncompressed, &new_bad)?;
        r.write_compressed_chunk(31, 31, CompressionScheme::Uncompressed, &new_fresh)?;
        r.write_compressed_chunk(0, 0, CompressionScheme::Uncompressed, &new_good)?;
        Ok(())
    })
    .unwrap();

    let after = file_len(&path);
    assert_eq!(after, len);
    // The file must stay in the low-MiB range, nowhere near 64 GiB.
    assert!(after < 4 * 1024 * 1024, "file grew to {after} bytes");
    assert!(after <= base.len() as u64 + 64 * 1024, "unexpected growth {after}");

    // Reopen and verify every write and every untouched good chunk.
    let mut r = Region::from_stream(File::open(&path).unwrap()).unwrap();
    assert_eq!(&r.read_chunk(10, 10).unwrap().unwrap(), &new_bad);
    assert_eq!(&r.read_chunk(31, 31).unwrap().unwrap(), &new_fresh);
    assert_eq!(&r.read_chunk(0, 0).unwrap().unwrap(), &new_good);
    for (&(x, z), want) in &expected {
        if (x, z) == (0, 0) {
            continue; // rewritten above
        }
        assert_eq!(&r.read_chunk(x, z).unwrap().unwrap(), want, "slot ({x},{z})");
    }
    cleanup(&path);
}

#[test]
fn offset_zero_entry_does_not_clobber_header_on_write() {
    let (base, expected) = build_base();
    let path = write_temp(&base, "offset-zero");

    let mut d = std::fs::read(&path).unwrap();
    // Entry claims sector 0 (the location table itself) with one sector.
    set_loc(&mut d, 5, 5, 0, 1);
    std::fs::write(&path, &d).unwrap();

    // Snapshot the location table except the target entry.
    let table_before: Vec<u8> = d[..4096].to_vec();

    let payload = b"write-to-offset-zero-corrupt-slot".to_vec();
    save_file(&path, |r| {
        // First write to the header-pointing bad slot (old code overwrote the
        // location table here), then a second write to another slot (the
        // sequence that used to panic on the clobbered header).
        r.write_compressed_chunk(5, 5, CompressionScheme::Uncompressed, &payload)?;
        r.write_compressed_chunk(1, 0, CompressionScheme::Uncompressed, b"second-write")?;
        Ok(())
    })
    .unwrap();

    let after_bytes = std::fs::read(&path).unwrap();
    // All location entries except the two slots this test explicitly rewrote
    // ((x=5,z=5) -> slot 5*32+5 = 165, and (x=1,z=0) -> slot 0*32+1 = 1)
    // must be unchanged.
    for slot in 0..1024 {
        if slot == 5 * 32 + 5 || slot == 0 * 32 + 1 {
            continue;
        }
        assert_eq!(
            table_before[slot * 4..slot * 4 + 4],
            after_bytes[slot * 4..slot * 4 + 4],
            "location entry {slot} was clobbered"
        );
    }

    let mut r = Region::from_stream(File::open(&path).unwrap()).unwrap();
    assert_eq!(&r.read_chunk(5, 5).unwrap().unwrap(), &payload);
    assert_eq!(r.read_chunk(1, 0).unwrap().unwrap(), b"second-write");
    // Untouched good chunks survive (note (1,0) was rewritten in this test).
    for (&(x, z), want) in &expected {
        if (x, z) == (1, 0) {
            continue;
        }
        assert_eq!(&r.read_chunk(x, z).unwrap().unwrap(), want, "slot ({x},{z})");
    }
    cleanup(&path);
}

#[test]
fn overwrite_corrupt_slot_in_place_then_readback() {
    let (base, expected) = build_base();
    let path = write_temp(&base, "overwrite-bad");

    // Make (2,0) corrupt via a zero length field.
    let mut d = std::fs::read(&path).unwrap();
    set_chunk_length(&mut d, 2, 0, 0);
    std::fs::write(&path, &d).unwrap();

    let replacement = pattern(77, 2500);
    let before_len = file_len(&path);
    let saved_len = save_file(&path, |r| {
        r.write_compressed_chunk(2, 0, CompressionScheme::Uncompressed, &replacement)
    })
    .unwrap();
    let after_len = file_len(&path);
    assert_eq!(after_len, saved_len);

    let mut r = Region::from_stream(File::open(&path).unwrap()).unwrap();
    assert_eq!(&r.read_chunk(2, 0).unwrap().unwrap(), &replacement);
    for (&(x, z), want) in &expected {
        if (x, z) == (2, 0) {
            continue;
        }
        assert_eq!(&r.read_chunk(x, z).unwrap().unwrap(), want);
    }

    // Size bound: growth must be within 1.25 * (written payload + 4 KiB).
    let growth = after_len.saturating_sub(before_len);
    let w = replacement.len() as u128;
    let g = growth as u128;
    assert!(g * 4 <= (w + 4096) * 5, "growth {growth} violates size bound for W={}", replacement.len());
    cleanup(&path);
}

#[test]
fn delete_good_and_bad_slots_and_add_new() {
    let (base, expected) = build_base();
    let path = write_temp(&base, "delete-add");

    // Corrupt the alias target setup: make (30,30) alias (0,0).
    let mut d = std::fs::read(&path).unwrap();
    let (off, cnt) = loc_fields(&d, 0, 0);
    set_loc(&mut d, 30, 30, off, cnt as u8);
    std::fs::write(&path, &d).unwrap();

    let added = b"brand-new-chunk-after-deletes".to_vec();
    save_file(&path, |r| {
        r.remove_chunk(0, 0)?; // delete a good slot
        r.remove_chunk(30, 30)?; // delete the aliased/damaged slot
        r.remove_chunk(7, 7)?; // deleting a never-present slot is fine
        r.write_compressed_chunk(7, 7, CompressionScheme::Uncompressed, &added)?;
        Ok(())
    })
    .unwrap();

    let mut r = Region::from_stream(File::open(&path).unwrap()).unwrap();
    assert!(matches!(r.read_chunk(0, 0), Ok(None)));
    assert!(matches!(r.read_chunk(30, 30), Ok(None)));
    assert_eq!(&r.read_chunk(7, 7).unwrap().unwrap(), &added);
    for (&(x, z), want) in &expected {
        if (x, z) == (0, 0) {
            continue; // deleted
        }
        assert_eq!(&r.read_chunk(x, z).unwrap().unwrap(), want, "slot ({x},{z})");
    }
    cleanup(&path);
}

#[test]
fn tiny_and_empty_files_open_and_allow_writes() {
    for bytes in [Vec::new(), vec![0u8; 100], vec![0x00, 0x00, 0x02, 0x01]] {
        let mut r = Region::from_stream(Cursor::new(bytes)).unwrap();
        // Every slot read is safe (None or Err), no panic.
        let mut any_present = false;
        for z in 0..32 {
            for x in 0..32 {
                match r.read_chunk(x, z) {
                    Ok(Some(_)) => any_present = true,
                    Ok(None) => {}
                    Err(_) => {}
                }
            }
        }
        assert!(!any_present);

        // A write then roundtrip works even on the degenerate input.
        let payload = b"survive-tiny-file".to_vec();
        r.write_compressed_chunk(0, 0, CompressionScheme::Uncompressed, &payload)
            .unwrap();
        let out = r.into_inner().unwrap().into_inner();
        let mut r2 = Region::from_stream(Cursor::new(out)).unwrap();
        assert_eq!(&r2.read_chunk(0, 0).unwrap().unwrap(), &payload);
    }
}

#[test]
fn unknown_compression_scheme_is_error_not_panic() {
    let (base, _) = build_base();
    let mut d = base;
    // Repoint an empty slot (31,31) at a freshly appended sector and craft scheme 9.
    let new_off = (d.len() / 4096) as u64; // base is sector-aligned
    set_loc(&mut d, 31, 31, new_off, 1);
    let target = (new_off * 4096) as usize;
    d.resize(target + 4096, 0); // allocate the new sector
    let mut hdr = Vec::new();
    hdr.extend_from_slice(&10u32.to_be_bytes()); // length field = 10 (includes scheme)
    hdr.push(9); // unknown scheme
    hdr.extend_from_slice(&[0u8; 9]);
    d[target..target + hdr.len()].copy_from_slice(&hdr);

    let mut r = Region::from_stream(Cursor::new(d)).unwrap();
    match r.read_chunk(31, 31) {
        Err(Error::UnknownCompression(9)) => {}
        other => panic!("expected UnknownCompression(9), got {other:?}"),
    }
}

#[test]
fn repeated_writes_and_saves_keep_size_bounded() {
    // Simulate the "write three chunks to a ~4 MiB damaged region" scenario on
    // a File, checking the size metric after the final save.
    let mut base = vec![0u8; 4 * 1024 * 1024];
    // Minimal valid location table: three slots pointing at sane sectors inside.
    set_loc(&mut base, 0, 0, 2, 1);
    set_loc(&mut base, 1, 0, 3, 1);
    set_loc(&mut base, 2, 0, 4, 1);
    // Put valid-ish uncompressed records at those sectors (small).
    for (slot_x, off) in [(0usize, 2u64), (1, 3), (2, 4)] {
        let p = (off * 4096) as usize;
        let rec = {
            let payload = format!("orig-{slot_x}").into_bytes();
            let mut r = Vec::new();
            r.extend_from_slice(&((payload.len() as u32) + 1).to_be_bytes());
            r.push(3);
            r.extend_from_slice(&payload);
            r
        };
        base[p..p + rec.len()].copy_from_slice(&rec);
    }
    // Add the classic huge garbage offset to a fourth slot.
    set_loc(&mut base, 5, 0, 0x00FF_FFFF, 255);

    let path = write_temp(&base, "four-mib-three-writes");
    let w1 = pattern(11, 3000);
    let w2 = pattern(12, 6000);
    let w3 = pattern(13, 100);
    let before = file_len(&path);
    let saved = save_file(&path, |r| {
        r.write_compressed_chunk(0, 0, CompressionScheme::Uncompressed, &w1)?;
        r.write_compressed_chunk(1, 0, CompressionScheme::Uncompressed, &w2)?;
        r.write_compressed_chunk(2, 0, CompressionScheme::Uncompressed, &w3)?;
        r.write_compressed_chunk(5, 0, CompressionScheme::Uncompressed, b"garbage-slot-fixed")?;
        Ok(())
    })
    .unwrap();
    let after = file_len(&path);
    assert_eq!(after, saved);
    assert!(after < 8 * 1024 * 1024, "logical size blew up: {after}");

    // Size metric for the aggregate written payloads (the three main writes;
    // the fourth is tiny). Conservative check per total W.
    let total_w = (w1.len() + w2.len() + w3.len() + 20) as u128;
    let growth = after.saturating_sub(before) as u128;
    assert!(growth * 4 <= (total_w + 4096) * 5, "size bound: growth={growth} W={total_w}");

    let mut r = Region::from_stream(File::open(&path).unwrap()).unwrap();
    assert_eq!(&r.read_chunk(0, 0).unwrap().unwrap(), &w1);
    assert_eq!(&r.read_chunk(1, 0).unwrap().unwrap(), &w2);
    assert_eq!(&r.read_chunk(2, 0).unwrap().unwrap(), &w3);
    assert_eq!(
        &r.read_chunk(5, 0).unwrap().unwrap(),
        b"garbage-slot-fixed"
    );
    cleanup(&path);
}

#[test]
fn inflated_sector_count_does_not_bloat_save_and_meets_size_metric() {
    // Regression for a mutation found by the fuzzer: a location entry keeps a
    // valid in-file offset but its sector-count byte is corrupted to a large
    // value. The legacy end-marker formula trusted that count and placed a
    // small write hundreds of sectors past EOF (~741 KiB output for a 32 KiB
    // input). The hardened index routes such an entry to the safe watermark.
    let (base, expected) = build_base();
    let path = write_temp(&base, "inflated-count");

    let mut d = std::fs::read(&path).unwrap();
    let (off, _cnt) = loc_fields(&d, 4, 4);
    assert!(off >= 2);
    set_loc(&mut d, 4, 4, off, 200); // claimed extent runs far past EOF
    std::fs::write(&path, &d).unwrap();
    let before = file_len(&path);

    let w = 1212usize;
    let payload = pattern(200, w);
    save_file(&path, |r| {
        r.write_compressed_chunk(31, 31, CompressionScheme::Uncompressed, &payload)
    })
    .unwrap();

    let after = file_len(&path);
    assert!(after < 128 * 1024, "inflated count caused growth to {after}");
    let growth = after.saturating_sub(before) as u128;
    let w128 = w as u128;
    // The contractual size bound: growth <= 1.25 * (written data + 4 KiB).
    assert!(growth * 4 <= (w128 + 4096) * 5, "growth={growth} W={w}");

    let mut r = Region::from_stream(File::open(&path).unwrap()).unwrap();
    assert_eq!(&r.read_chunk(31, 31).unwrap().unwrap(), &payload);
    // The inflated slot is the corrupt one; every other originally good chunk
    // (in particular the non-inflated ones) stays byte-identical.
    for (&(x, z), want) in &expected {
        if (x, z) == (4, 4) {
            assert!(r.read_chunk(x, z).is_err());
            continue;
        }
        assert_eq!(&r.read_chunk(x, z).unwrap().unwrap(), want, "slot ({x},{z})");
    }
    cleanup(&path);
}

#[test]
fn zlib_chunk_roundtrip_on_damaged_file_via_cli_style_flow() {
    let (base, expected) = build_base();
    let path = write_temp(&base, "zlib-flow");
    let payload = pattern(42, 4096);
    let before = file_len(&path);
    save_file(&path, |r| r.write_chunk(30, 30, &payload)).unwrap();
    let after = file_len(&path);
    // New 1-sector-ish append; bound check against the uncompressed input size
    // is intentionally strict only on the sector rounding.
    let growth = after.saturating_sub(before);
    assert!(growth <= 4096 + 4096, "unexpected growth {growth}");

    let mut r = Region::from_stream(File::open(&path).unwrap()).unwrap();
    assert_eq!(&r.read_chunk(30, 30).unwrap().unwrap(), &payload);
    for (&(x, z), want) in &expected {
        assert_eq!(&r.read_chunk(x, z).unwrap().unwrap(), want);
    }
    cleanup(&path);
}
