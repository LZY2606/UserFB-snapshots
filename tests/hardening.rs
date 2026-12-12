//! Regression tests for the cabinet hardening work:
//! - legal CAB writings (gaps, reordered manifest, zero-size entries, reserve
//!   areas + checksums, multiple folders, standard/chained MSZIP) read
//!   byte-for-byte identically through the by-name and sequential paths;
//! - malformed packages fail with `InvalidData`/`UnexpectedEof`, never panic
//!   and never yield truncated or duplicated data;
//! - the incident sample packages behave as required.

use std::io::{self, Cursor, Read};
use std::panic::{self, AssertUnwindSafe};

use cab::Cabinet;

type EntryOutcome = (String, Result<Vec<u8>, io::Error>);
type SweepResult = thread::Result<Vec<EntryOutcome>>;

fn drain<R: Read>(reader: &mut R) -> io::Result<Vec<u8>> {
    let mut out = Vec::new();
    reader.read_to_end(&mut out)?;
    Ok(out)
}

fn entry_names(cabinet: &Cabinet<Cursor<&'static [u8]>>) -> Vec<String> {
    cabinet
        .folder_entries()
        .flat_map(|folder| folder.file_entries())
        .map(|file| file.name().to_owned())
        .collect()
}

/// Read every entry by name and return `(name, bytes)` pairs.  Panics are
/// caught so a panic in the library fails the test with a clear message.
fn read_all_by_name(bytes: &'static [u8]) -> SweepResult {
    panic::catch_unwind(AssertUnwindSafe(|| {
        let mut cabinet = Cabinet::new(Cursor::new(bytes)).unwrap();
        let names = entry_names(&cabinet);
        names
            .into_iter()
            .map(|name| {
                let result = cabinet
                    .read_file(&name)
                    .and_then(|mut reader| drain(&mut reader));
                (name, result)
            })
            .collect()
    }))
}

mod thread {
    pub type Result<T> = std::result::Result<T, Box<dyn std::any::Any + Send>>;
}

/// Run the sequential iterator to completion, draining every yielded reader.
fn read_all_sequential(bytes: &'static [u8]) -> SweepResult {
    panic::catch_unwind(AssertUnwindSafe(|| {
        let cabinet = Cabinet::new(Cursor::new(bytes)).unwrap();
        let mut all_files = cabinet.all_files();
        let mut results = Vec::new();
        while let Some((entry, mut reader)) = all_files.next_file() {
            let result = drain(&mut reader);
            results.push((entry.name().to_owned(), result));
        }
        results
    }))
}

fn assert_allowed_kind(error: &io::Error, context: &str) {
    assert!(
        matches!(
            error.kind(),
            io::ErrorKind::InvalidData | io::ErrorKind::UnexpectedEof
        ),
        "{context}: unexpected error kind {:?}: {error}",
        error.kind()
    );
}

// ---------------------------------------------------------------------------
// Legal packages
// ---------------------------------------------------------------------------

#[test]
fn legal_gaps_and_reordered_manifest_read_both_paths() {
    let cab: &[u8] = include_bytes!("fixtures/legal-gaps-reorder.cab");
    let a: &[u8] = include_bytes!("fixtures/legal-gaps-reorder.a.txt.bin");
    let b: &[u8] = include_bytes!("fixtures/legal-gaps-reorder.b.txt.bin");
    let c: &[u8] = include_bytes!("fixtures/legal-gaps-reorder.c.txt.bin");

    let mut cabinet = Cabinet::new(Cursor::new(cab)).unwrap();
    // The file table lists entries in a different order than their offsets.
    assert_eq!(entry_names(&cabinet), vec!["c.txt", "a.txt", "b.txt"]);

    assert_eq!(drain(&mut cabinet.read_file("a.txt").unwrap()).unwrap(), a);
    assert_eq!(drain(&mut cabinet.read_file("b.txt").unwrap()).unwrap(), b);
    assert_eq!(drain(&mut cabinet.read_file("c.txt").unwrap()).unwrap(), c);

    let seq = read_all_sequential(cab).unwrap();
    assert_eq!(seq.len(), 3);
    let mut by_name_map = std::collections::BTreeMap::new();
    for (name, result) in seq {
        let bytes = result.unwrap();
        let expected = match name.as_str() {
            "a.txt" => a,
            "b.txt" => b,
            "c.txt" => c,
            other => panic!("unexpected entry {other}"),
        };
        assert_eq!(bytes, expected, "sequential content mismatch for {name}");
        by_name_map.insert(name, bytes);
    }
    // The two extraction paths must agree for every entry.
    for name in ["a.txt", "b.txt", "c.txt"] {
        let via_name = drain(&mut cabinet.read_file(name).unwrap()).unwrap();
        assert_eq!(via_name, by_name_map[name]);
    }
}

#[test]
fn legal_folder_with_only_zero_size_entries() {
    let cab: &[u8] = include_bytes!("fixtures/legal-empty.cab");
    let mut cabinet = Cabinet::new(Cursor::new(cab)).unwrap();
    let folder = cabinet.folder_entries().next().unwrap();
    assert_eq!(folder.num_data_blocks(), 0);
    assert_eq!(entry_names(&cabinet).len(), 3);

    for name in ["empty-one.txt", "empty-two.txt", "empty-three.txt"] {
        let mut reader = cabinet.read_file(name).unwrap();
        assert_eq!(drain(&mut reader).unwrap(), b"");
    }

    let seq = read_all_sequential(cab).unwrap();
    assert_eq!(seq.len(), 3);
    for (name, result) in seq {
        assert_eq!(result.unwrap(), Vec::<u8>::new(), "{name} must be empty");
    }
}

#[test]
fn legal_package_with_reserve_areas_and_checksum() {
    let cab: &[u8] = include_bytes!("fixtures/legal-reserve-checksum.cab");
    let one: &[u8] =
        include_bytes!("fixtures/legal-reserve-checksum.one.txt.bin");
    let two: &[u8] =
        include_bytes!("fixtures/legal-reserve-checksum.two.bin.bin");

    let mut cabinet = Cabinet::new(Cursor::new(cab)).unwrap();
    assert_eq!(cabinet.reserve_data(), b"HDRS");
    let folder = cabinet.folder_entries().next().unwrap();
    assert_eq!(folder.reserve_data(), b"FDR");
    assert_eq!(folder.num_data_blocks(), 1);

    // Successful reads mean the nonzero block checksum verified.
    assert_eq!(
        drain(&mut cabinet.read_file("one.txt").unwrap()).unwrap(),
        one
    );
    assert_eq!(
        drain(&mut cabinet.read_file("two.bin").unwrap()).unwrap(),
        two
    );

    let seq = read_all_sequential(cab).unwrap();
    let map: std::collections::BTreeMap<_, _> = seq
        .into_iter()
        .map(|(name, result)| (name, result.unwrap()))
        .collect();
    assert_eq!(map["one.txt"], one);
    assert_eq!(map["two.bin"], two);
}

#[test]
fn legal_package_with_multiple_data_regions() {
    let cab: &[u8] = include_bytes!("fixtures/legal-multi-folder.cab");
    let plain: &[u8] =
        include_bytes!("fixtures/legal-multi-folder.plain.txt.bin");
    let zipped: &[u8] =
        include_bytes!("fixtures/legal-multi-folder.zipped.txt.bin");

    let mut cabinet = Cabinet::new(Cursor::new(cab)).unwrap();
    let folders: Vec<_> = cabinet.folder_entries().collect();
    assert_eq!(folders.len(), 2);
    assert_eq!(folders[0].compression_type(), cab::CompressionType::None);
    assert_eq!(folders[1].compression_type(), cab::CompressionType::MsZip);

    assert_eq!(
        drain(&mut cabinet.read_file("plain.txt").unwrap()).unwrap(),
        plain
    );
    assert_eq!(
        drain(&mut cabinet.read_file("zipped.txt").unwrap()).unwrap(),
        zipped
    );

    let seq = read_all_sequential(cab).unwrap();
    let map: std::collections::BTreeMap<_, _> = seq
        .into_iter()
        .map(|(name, result)| (name, result.unwrap()))
        .collect();
    assert_eq!(map["plain.txt"], plain);
    assert_eq!(map["zipped.txt"], zipped);
}

#[test]
fn legal_mszip_with_gaps_and_independent_blocks() {
    let cab: &[u8] = include_bytes!("fixtures/legal-mszip-gaps.cab");
    let x: &[u8] = include_bytes!("fixtures/legal-mszip-gaps.x.bin.bin");
    let y: &[u8] = include_bytes!("fixtures/legal-mszip-gaps.y.bin.bin");

    let mut cabinet = Cabinet::new(Cursor::new(cab)).unwrap();
    assert_eq!(drain(&mut cabinet.read_file("x.bin").unwrap()).unwrap(), x);
    assert_eq!(drain(&mut cabinet.read_file("y.bin").unwrap()).unwrap(), y);

    let seq = read_all_sequential(cab).unwrap();
    let map: std::collections::BTreeMap<_, _> = seq
        .into_iter()
        .map(|(name, result)| (name, result.unwrap()))
        .collect();
    assert_eq!(map["x.bin"], x);
    assert_eq!(map["y.bin"], y);
}

#[test]
fn vendor_driver_pack_chained_mszip_matches_reference() {
    let cab: &[u8] = include_bytes!("../samples/driver-pack.cab");
    let expected = [
        (
            "setup.inf",
            include_bytes!("fixtures/driver-pack.setup.inf.expected")
                as &[u8],
        ),
        (
            "netdrv.sys",
            include_bytes!("fixtures/driver-pack.netdrv.sys.expected")
                as &[u8],
        ),
        (
            "netdrv.cat",
            include_bytes!("fixtures/driver-pack.netdrv.cat.expected")
                as &[u8],
        ),
        (
            "readme.txt",
            include_bytes!("fixtures/driver-pack.readme.txt.expected")
                as &[u8],
        ),
        (
            "license.txt",
            include_bytes!("fixtures/driver-pack.license.txt.expected")
                as &[u8],
        ),
    ];

    let mut cabinet = Cabinet::new(Cursor::new(cab)).unwrap();
    for (name, wanted) in expected {
        let got = drain(&mut cabinet.read_file(name).unwrap()).unwrap();
        assert_eq!(got, wanted, "by-name mismatch for {name}");
    }

    let seq = read_all_sequential(cab).unwrap();
    assert_eq!(seq.len(), expected.len());
    let map: std::collections::BTreeMap<_, _> = seq
        .into_iter()
        .map(|(name, result)| (name, result.unwrap()))
        .collect();
    for (name, wanted) in expected {
        assert_eq!(map[name], wanted, "sequential mismatch for {name}");
    }
}

#[test]
fn high_compression_but_within_ratio_is_still_read_fully() {
    // 40 x 32 KiB of zeroes in MSZIP blocks; the delivered/on-disk ratio is
    // well under 1024, so the output bound must not reject this valid package.
    let cab: &[u8] = include_bytes!("fixtures/cap-bomb.cab");
    let cab_len = cab.len() as u64;
    let mut cabinet = Cabinet::new(Cursor::new(cab)).unwrap();
    let bytes = drain(&mut cabinet.read_file("bomb.bin").unwrap()).unwrap();
    assert_eq!(bytes.len(), 40 * 32768);
    assert!(bytes.iter().all(|&b| b == 0));
    assert!((bytes.len() as u64) <= 1024 * cab_len);

    let seq = read_all_sequential(cab).unwrap();
    let (_, result) = seq.into_iter().next().unwrap();
    assert_eq!(result.unwrap().len(), 40 * 32768);
}

// ---------------------------------------------------------------------------
// Incident packages from the field
// ---------------------------------------------------------------------------

#[test]
fn incident_field_upload_17_is_rejected_without_panic_or_short_data() {
    let cab: &[u8] = include_bytes!("../samples/field-upload-17.cab");
    let outcomes = read_all_by_name(cab).unwrap();
    assert_eq!(outcomes.len(), 3);
    let mut delivered = 0usize;
    for (name, result) in outcomes {
        match result {
            Ok(_bytes) => panic!(
                "{name} must not read successfully from corrupt package"
            ),
            Err(error) => {
                assert_allowed_kind(&error, &format!("field-upload {name}"));
                assert!(
                    error.to_string().contains("400")
                        || error.to_string().contains("Uncompressed")
                );
            }
        }
        delivered += 0;
    }
    assert_eq!(delivered, 0);

    let seq = read_all_sequential(cab).unwrap();
    assert_eq!(seq.len(), 3);
    for (name, result) in seq {
        let error =
            result.expect_err("sequential path must reject field-upload");
        assert_allowed_kind(&error, &format!("field-upload seq {name}"));
    }
}

#[test]
fn incident_quota_alert_overlapping_entries_are_rejected() {
    let cab: &[u8] = include_bytes!("../samples/quota-alert.cab");
    let outcomes = read_all_by_name(cab).unwrap();
    assert_eq!(outcomes.len(), 300);
    let mut saw_overlap = false;
    for (name, result) in outcomes {
        let error = match result {
            Ok(bytes) => panic!(
                "{name} must not read from overlapping package (got {} bytes)",
                bytes.len()
            ),
            Err(error) => error,
        };
        assert_allowed_kind(&error, &format!("quota {name}"));
        if error.to_string().contains("overlap") {
            saw_overlap = true;
        }
    }
    assert!(saw_overlap, "expected an overlap error");

    let seq = read_all_sequential(cab).unwrap();
    assert_eq!(seq.len(), 300);
    for (_, result) in seq {
        assert!(result.is_err());
    }
}

// ---------------------------------------------------------------------------
// Hand-crafted malformed fixtures
// ---------------------------------------------------------------------------

#[test]
fn malformed_fixtures_all_fail_cleanly() {
    let files = [
        include_bytes!("fixtures/bad-block-too-big.cab") as &[u8],
        include_bytes!("fixtures/bad-range-outside.cab") as &[u8],
        include_bytes!("fixtures/bad-mszip-length.cab") as &[u8],
        include_bytes!("fixtures/bad-truncated.cab") as &[u8],
    ];
    for (index, cab) in files.iter().enumerate() {
        let outcomes = read_all_by_name(cab).unwrap();
        assert!(!outcomes.is_empty(), "case {index} should list entries");
        for (name, result) in outcomes {
            let error = match result {
                Ok(bytes) => panic!(
                    "malformed case {index} entry {name} unexpectedly read {} bytes",
                    bytes.len()
                ),
                Err(error) => error,
            };
            assert_allowed_kind(
                &error,
                &format!("malformed case {index} {name}"),
            );
        }
        let seq = read_all_sequential(cab).unwrap();
        for (name, result) in seq {
            let error = result.unwrap_err();
            assert_allowed_kind(
                &error,
                &format!("malformed case {index} seq {name}"),
            );
        }
    }
}
