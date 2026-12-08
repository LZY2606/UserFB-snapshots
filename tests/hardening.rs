//! Regression tests for the hardened reader: malformed archives must end in
//! `io::Error` or a clean parse (never panic/hang), allocations stay bounded,
//! truncated bodies are reported, and the previously working PAX length
//! framing (binary xattr values with embedded newlines) stays byte-exact.

use std::io::{Cursor, Read};

use tar::{Archive, EntryType, GnuExtSparseHeader, Header, PaxExtensions};

const SAMPLES: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/replay/samples/");

fn sample(name: &str) -> Vec<u8> {
    std::fs::read(format!("{SAMPLES}{name}")).expect("sample exists")
}

/// Walk every entry the way the upload service's replay does: inspect
/// path/link/PAX metadata and read each body to EOF. PAX record errors are
/// skipped via `flatten`, matching `replay/src/main.rs`.
fn walk_lenient(data: &[u8]) -> std::io::Result<u64> {
    let mut ar = Archive::new(Cursor::new(data.to_vec()));
    let mut n = 0u64;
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

#[test]
fn replay_samples_never_panic_or_hang() {
    // The two "good" archives must keep parsing.
    assert_eq!(walk_lenient(&sample("good-longname.tar")).unwrap(), 1);
    assert_eq!(walk_lenient(&sample("good-xattr.tar")).unwrap(), 1);

    // A single bad PAX record is allowed to be ignored: these complete.
    assert_eq!(walk_lenient(&sample("reject-0193.tar")).unwrap(), 1);
    assert_eq!(walk_lenient(&sample("reject-0417.tar")).unwrap(), 1);

    // Oversized extension declaration and an impossible sparse map must be
    // reported as io::Error, not abort the process or spin.
    let err = walk_lenient(&sample("reject-0522.tar")).unwrap_err();
    assert!(
        err.to_string().contains("allocation limit"),
        "unexpected error: {err}"
    );
    let err = walk_lenient(&sample("reject-0871.tar")).unwrap_err();
    assert!(
        err.to_string().contains("real size") || err.to_string().contains("sparse"),
        "unexpected error: {err}"
    );
}

#[test]
fn good_xattr_binary_value_with_newline_is_byte_exact() {
    let data = sample("good-xattr.tar");
    let mut ar = Archive::new(Cursor::new(data));
    let mut e = ar.entries().unwrap().next().unwrap().unwrap();

    assert_eq!(&*e.path_bytes(), b"exports/2024/report.csv");
    let pax = e.pax_extensions().unwrap().unwrap();
    let records: Vec<(Vec<u8>, Vec<u8>)> = pax
        .map(|r| {
            let r = r.unwrap();
            (r.key_bytes().to_vec(), r.value_bytes().to_vec())
        })
        .collect();

    let xattr = records
        .iter()
        .find(|(k, _)| k == b"SCHILY.xattr.user.checksum")
        .expect("binary xattr PAX record present");
    // The value contains NUL, 0x13, an embedded LF, 0xa7, '=' and a trailing
    // LF; length-prefix framing must preserve every byte.
    assert_eq!(xattr.1, vec![0x00, 0x13, 0x0a, 0xa7, b'=', 0x0a]);

    let mut body = Vec::new();
    e.read_to_end(&mut body).unwrap();
    assert_eq!(body, b"id,total\n1,42\n");
    assert_eq!(body.len() as u64, e.size());
}

#[test]
fn good_longname_path_and_body_byte_exact() {
    let data = sample("good-longname.tar");
    let mut ar = Archive::new(Cursor::new(data));
    let mut e = ar.entries().unwrap().next().unwrap().unwrap();

    let path = e.path_bytes();
    assert!(path.starts_with(b"exports/nested-directory/"));
    assert!(path.ends_with(b"nested-directory/report.csv"));
    assert!(!path.contains(&0));
    assert_eq!(path.len(), 222);

    let mut body = Vec::new();
    e.read_to_end(&mut body).unwrap();
    assert_eq!(body, b"a,b\n");
    assert_eq!(body.len() as u64, e.size());
}

#[test]
fn pax_length_beyond_buffer_is_error_then_none() {
    // reject-0193 shape: the single 22-byte record declares length 64.
    let buf = b"64 path=uploads/a.txt\n";
    assert_eq!(buf.len(), 22);
    let mut it = PaxExtensions::new(buf);
    let first = it.next();
    assert!(matches!(first, Some(Err(_))), "expected the bad record to error");
    // The iterator must terminate afterwards instead of re-yielding the same
    // error (the old slicing bug panicked here).
    assert!(it.next().is_none());
    assert!(it.next().is_none());
}

#[test]
fn pax_record_without_equals_is_skipped_and_iteration_continues() {
    // reject-0417 shape: a well-framed record whose body has no '='.
    let bad = b"22 comment:nightly 42\n";
    assert_eq!(bad.len(), 22);
    // Followed by a valid single-digit-length record "6 a=b\n".
    let good = b"6 a=b\n";
    assert_eq!(good.len(), 6);
    let mut buf = Vec::new();
    buf.extend_from_slice(bad);
    buf.extend_from_slice(good);

    let mut it = PaxExtensions::new(&buf);
    assert!(matches!(it.next(), Some(Err(_))));
    let ok = it.next().unwrap().unwrap();
    assert_eq!(ok.key_bytes(), b"a");
    assert_eq!(ok.value_bytes(), b"b");
    assert!(it.next().is_none());
}

#[test]
fn pax_huge_length_does_not_panic_in_debug_overflow_checks() {
    // A length field naming a gigantic record inside a tiny buffer.
    let buf = b"999999999999999999999999999999 x=y\n";
    let mut it = PaxExtensions::new(buf);
    assert!(matches!(it.next(), Some(Err(_))));
    assert!(it.next().is_none());
}

#[test]
fn truncated_entry_body_errors_on_read() {
    // Header declares 100 body bytes; only 14 are present before EOF and no
    // archive terminator follows.
    let mut h = Header::new_ustar();
    h.set_path("f.txt").unwrap();
    h.set_size(100);
    h.set_entry_type(EntryType::Regular);
    h.set_cksum();
    let mut data = h.as_bytes().to_vec();
    data.extend_from_slice(b"only-fourteen"); // 13 bytes of a declared 100
    assert_eq!(data.len(), 512 + 13);

    let err = walk_lenient(&data).unwrap_err();
    assert!(
        err.to_string().contains("unexpected EOF"),
        "expected unexpected EOF, got {err}"
    );
}

#[test]
fn malformed_octal_size_field_is_bad_archive() {
    let mut h = Header::new_ustar();
    h.set_path("f.txt").unwrap();
    h.set_size(0);
    h.set_entry_type(EntryType::Regular);
    h.set_cksum();
    let mut bytes = *h.as_bytes();
    // Replace the size field (offset 124, 12 bytes) with invalid octal digits.
    bytes[124..136].copy_from_slice(b"999999999999");
    // Recompute the checksum over the patched header (cksum field = spaces).
    let sum: u32 = bytes[..148]
        .iter()
        .chain(std::iter::repeat(&b' ').take(8))
        .chain(&bytes[156..])
        .map(|b| *b as u32)
        .sum();
    let cksum_field = format!("{sum:06o}\0 ").into_bytes();
    assert_eq!(cksum_field.len(), 8);
    bytes[148..156].copy_from_slice(&cksum_field);

    let err = walk_lenient(&bytes).unwrap_err();
    assert!(
        err.to_string().contains("numeric field") || err.to_string().contains("checksum"),
        "unexpected error: {err}"
    );
}

#[test]
fn huge_gnu_longname_size_is_rejected_before_allocation() {
    let mut h = Header::new_gnu();
    h.set_path("././@LongLink").unwrap();
    h.set_size(8_589_934_591); // 2^33 - 1, the reject-0522 value
    h.set_entry_type(EntryType::GNULongName);
    h.set_cksum();
    let mut data = h.as_bytes().to_vec();
    data.extend_from_slice(b"uploads/uploads/");

    let err = walk_lenient(&data).unwrap_err();
    assert!(err.to_string().contains("allocation limit"), "got {err}");

    // The shipped sample exercises the same path end to end.
    let err = walk_lenient(&sample("reject-0522.tar")).unwrap_err();
    assert!(err.to_string().contains("allocation limit"), "got {err}");
}

/// Build a GNU sparse archive with `nseg` data segments laid out exactly like
/// the replay benchmark: 4096-byte holes, 512-byte data blocks carrying a
/// deterministic pattern, chained 21-entry extension headers.
fn sparse_archive(nseg: u64) -> Vec<u8> {
    fn hdr(name: &str, size: u64, typ: u8) -> Header {
        let mut h = Header::new_gnu();
        h.set_path(name).unwrap();
        h.set_size(size);
        h.set_mode(0o644);
        h.set_entry_type(EntryType::new(typ));
        h
    }
    let (hole, blk) = (4096u64, 512u64);
    let mut blocks: Vec<(u64, u64)> = Vec::new();
    let mut off = 0u64;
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
        let mut ext = GnuExtSparseHeader::new();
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

#[test]
fn sparse_many_segments_reads_exactly_size_with_correct_bytes() {
    for &nseg in &[0u64, 1, 7, 22, 100, 5000] {
        let data = sparse_archive(nseg);
        let mut ar = Archive::new(Cursor::new(data));
        let mut entries = ar.entries().unwrap();
        let mut e = entries.next().unwrap().unwrap();
        let declared = e.size();

        let mut out = Vec::new();
        e.read_to_end(&mut out).unwrap();
        assert_eq!(out.len() as u64, declared, "nseg={nseg} byte count");

        let (hole, blk) = (4096u64, 512u64);
        let real = nseg * (hole + blk) + hole;
        assert_eq!(declared, real, "nseg={nseg} size()");

        // Every gap byte must be zero and every data byte must match the
        // deterministic archive pattern at its mapped file offset.
        for i in 0..nseg {
            let gap_start = i * (hole + blk);
            for k in 0..hole {
                assert_eq!(out[(gap_start + k) as usize], 0, "hole nseg={nseg} i={i} k={k}");
            }
            let data_off = i * (hole + blk) + hole;
            for k in 0..blk {
                let file_pos = (data_off + k) as usize;
                let archive_pos = (i * blk + k) as usize;
                let expected = (archive_pos * 7 % 251) as u8;
                assert_eq!(out[file_pos], expected, "data nseg={nseg} i={i} k={k}");
            }
        }
        // Trailing hole after the last data block.
        let last_data_end = nseg * (hole + blk);
        for p in last_data_end..real {
            assert_eq!(out[p as usize], 0, "trailing hole nseg={nseg}");
        }

        // The generator appends two zero blocks; the iterator must end.
        assert!(entries.next().is_none(), "nseg={nseg} unexpected extra entry");
    }
}

#[test]
fn truncated_sparse_data_errors_during_body_read() {
    // A well-formed 100-segment sparse map, but the archive is cut while the
    // stored data chunks are still being delivered. The map validates, but
    // reading the body must surface unexpected EOF rather than a short file.
    let full = sparse_archive(100);
    let cut = full.len() - 20_000;
    let truncated = full[..cut].to_vec();
    let err = walk_lenient(&truncated).unwrap_err();
    assert!(
        err.to_string().contains("unexpected EOF")
            || err.to_string().contains("failed to read"),
        "unexpected error: {err}"
    );
}

#[test]
fn bad_sparse_map_jumping_beyond_real_size_errors() {
    // Hand-built reject-0871-style map: a binary-encoded ~2 TiB offset in
    // block 0 with length 512, then an octal block back at offset 512,
    // while real_size and the header size are both 1024.
    let mut h = Header::new_gnu();
    h.set_path("vm.img").unwrap();
    h.set_size(1024);
    h.set_entry_type(EntryType::new(b'S'));
    {
        let g = h.as_gnu_mut().unwrap();
        // Binary numeric extension: high bit set, value in the last 8 bytes
        // of the 12-byte field. 2_199_023_255_552 = 0x0000_0200_0000_0000.
        let mut off = [0u8; 12];
        off[0] = 0x80;
        let huge: u64 = 2_199_023_255_552;
        for (i, b) in (0..8).map(|i| ((huge >> (8 * (7 - i))) & 0xff) as u8).enumerate() {
            off[4 + i] = b;
        }
        g.sparse[0].offset.copy_from_slice(&off);
        g.sparse[0].set_length(512);
        g.sparse[1].set_offset(512);
        g.sparse[1].set_length(512);
        g.set_real_size(1024);
    }
    h.set_cksum();
    let mut data = h.as_bytes().to_vec();
    data.extend(std::iter::repeat(b'Z').take(1024));

    let err = walk_lenient(&data).unwrap_err();
    assert!(
        err.to_string().contains("real size") || err.to_string().contains("ordered"),
        "unexpected error: {err}"
    );
}
