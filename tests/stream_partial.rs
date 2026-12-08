//! Differential tests for `PartialJson`: however the bytes are cut into feeds, every result
//! must equal a one-piece `JsonValue::parse_with_config` of the same prefix.

use jiter::{JsonError, JsonErrorType, JsonValue, PartialJson, PartialMode};

type Outcome = Result<Option<JsonValue<'static>>, JsonError>;

fn allowed_if_partial(e: &JsonError) -> bool {
    matches!(
        e.error_type,
        JsonErrorType::EofWhileParsingList
            | JsonErrorType::EofWhileParsingObject
            | JsonErrorType::EofWhileParsingString
            | JsonErrorType::EofWhileParsingValue
            | JsonErrorType::ExpectedListCommaOrEnd
            | JsonErrorType::ExpectedObjectCommaOrEnd
    )
}

fn expected(prefix: &[u8], mode: PartialMode) -> Outcome {
    match JsonValue::parse_with_config(prefix, false, mode) {
        Ok(v) => Ok(Some(v.into_static())),
        Err(e) if allowed_if_partial(&e) => Ok(None),
        Err(e) => Err(e),
    }
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn range(&mut self, lo: usize, hi: usize) -> usize {
        lo + (self.next() % (hi - lo + 1) as u64) as usize
    }
}

/// Replay `data` in random cuts (including empty feeds) and compare every feed with the
/// one-piece parse of the exact prefix reached.
fn check_cuts(data: &[u8], mode: PartialMode, seed: u64, lo: usize, hi: usize) {
    let mut rng = Rng(seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1);
    let mut stream = PartialJson::new(mode);
    let mut at = 0;
    let mut feeds = 0;
    while at < data.len() {
        // occasionally insert an empty feed, which must not change anything
        if rng.next().is_multiple_of(7) {
            let got = stream.feed(&[]).map(|v| v.cloned());
            assert_eq!(got, expected(&data[..at], mode), "empty feed at {at}");
        }
        let end = (at + rng.range(lo, hi)).min(data.len());
        let got = stream.feed(&data[at..end]).map(|v| v.cloned());
        let want = expected(&data[..end], mode);
        assert_eq!(got, want, "mode {mode:?} cut {at}..{end} of {} bytes", data.len());
        at = end;
        feeds += 1;
        assert!(feeds <= data.len() + 5);
    }
    // once finished, further empty feeds keep returning the same result
    let final_result = expected(data, mode);
    for _ in 0..3 {
        assert_eq!(stream.feed(&[]).map(|v| v.cloned()), final_result);
    }
}

const HAND_CASES: &[&[u8]] = &[
    b"",
    b" ",
    b"   ",
    b"true",
    b"false",
    b"null",
    b"tru",
    b"nul",
    b"123",
    b"-123",
    b"-",
    b"0",
    b"0.5",
    b"0.",
    b"1e",
    b"1e+",
    b"2.5e-3",
    b"9223372036854775807",
    b"9223372036854775808",
    b"-9223372036854775809",
    b"123456789012345678901234567890",
    br#""string""#,
    br#""unterminated"#,
    br#""with\nescape"#,
    br#""trailing backslash \"#,
    br#""\u00e9""#,
    br#""\uD83D\uDCA9""#,
    br#""\uD83D"#,
    br#""bad \q escape""#,
    b"\"ctrl\x01char\"",
    b"[]",
    b"[",
    b"[ ",
    b"[1",
    b"[1,",
    b"[1, 2,]",
    b"[1, 2]",
    b"[[1], [2, [3]]]",
    b"{}",
    b"{",
    br#"{"a""#,
    br#"{"a": 1"#,
    br#"{"a": 1,"#,
    br#"{"a": 1,}"#,
    br#"{"a": "b", "c": [true, null, 0.5]}"#,
    br#"{"nested": {"x": {"y": ["z", 1]}}}"#,
    b"[1] x",
    b"1 2",
    b"[1]]",
    b"{4: 4}",
    b"[1, ;]",
    br#"{"a":1"b":2}"#,
    b"\"\\u",
    b"\"\\u12\"",
    // incomplete utf-8 across feeds
    b"\"caf\xc3\xa9\"",
    b"\"caf\xc3\"",
    b"\"caf\xc3\" rest",
    b"[\"\xc3\xa9\"]",
];

#[test]
fn hand_cases_every_cut_and_mode() {
    for mode in [PartialMode::On, PartialMode::TrailingStrings] {
        for (i, case) in HAND_CASES.iter().enumerate() {
            // every deterministic cut point, one byte at a time
            check_cuts(case, mode, i as u64, 1, 1);
            // and a few random chunkings
            for seed in 0..6 {
                check_cuts(case, mode, seed + 100, 1, 5);
            }
        }
    }
}

#[test]
fn full_documents_every_cut() {
    for path in [
        "./benches/pass1.json",
        "./benches/medium_response.json",
        "./examples/data/edit_file.json",
        "./examples/data/search_results.json",
    ] {
        let data = std::fs::read(path).unwrap();
        for mode in [PartialMode::On, PartialMode::TrailingStrings] {
            check_cuts(&data, mode, 1, 1, 1);
            for seed in 0..8 {
                check_cuts(&data, mode, seed, 1, 16);
            }
        }
    }
}

/// Random byte soup: most of it is not valid JSON, so this exercises the error paths and their
/// indices under arbitrary cuts.
#[test]
fn random_soup_matches_one_piece() {
    let alphabet: &[u8] = b"{}[]\",: truefalsnul0123456789.-+eE \\n\t\xc3\xa9\xd8\x3d";
    let mut rng = Rng(0xDEAD_BEEF);
    for trial in 0..400 {
        let len = rng.range(0, 120);
        let data: Vec<u8> = (0..len).map(|_| alphabet[(rng.next() as usize) % alphabet.len()]).collect();
        for mode in [PartialMode::On, PartialMode::TrailingStrings] {
            check_cuts(&data, mode, trial as u64, 1, 1 + (trial % 9));
        }
    }
}

/// A hard error is reported at exactly the feed where the prefix first produces it, and every
/// later feed returns the identical error. Only inputs that hard-error in partial modes belong
/// here; something like `{"a":1"b":2}`, which a partial parse tolerates, is covered byte-for-byte
/// by the differential cases above.
#[test]
fn error_is_sticky_and_accurate() {
    let cases: &[&[u8]] = &[
        b"[1, ;]",
        b"{4: 4}",
        b"\"bad \\q\"",
        b"01",
        b"[1, 2,]",
        b"truX",
    ];
    for case in cases {
        for mode in [PartialMode::On, PartialMode::TrailingStrings] {
            let mut stream = PartialJson::new(mode);
            let mut first_error: Option<JsonError> = None;
            for end in 1..=case.len() {
                let got = stream.feed(&case[end - 1..end]);
                let want = expected(&case[..end], mode);
                assert_eq!(got.map(|v| v.cloned()), want, "prefix {end} of {case:?}");
                if let Err(e) = want {
                    first_error = Some(e);
                    break;
                }
            }
            let first_error = first_error.expect("case eventually errors");
            // the stream is now finished: keep feeding the rest and always get the same error
            for _ in 0..5 {
                let err = stream.feed(b"xyz").unwrap_err();
                assert_eq!(err, first_error);
            }
            assert_eq!(stream.value().cloned(), None);
        }
    }
}

/// `PartialMode::Off` behaves like a strict parse: complete values are returned, unfinished
/// prefixes give `None`, and real errors still surface at the same feed.
#[test]
fn off_mode_completion_and_errors() {
    let complete: &[&[u8]] = &[
        b"123",
        b"true",
        b"null",
        br#""ok""#,
        b"[1, 2]",
        br#"{"a": 1}"#,
        b"  [true]  ",
    ];
    for case in complete {
        check_off(case, true);
    }
    let broken: &[&[u8]] = &[b"[1, ;]", b"{4: 4}", b"01", b"\"x\x01\"", b"truX"];
    for case in broken {
        check_off(case, false);
    }
}

fn check_off(data: &[u8], completes: bool) {
    let mut stream = PartialJson::new(PartialMode::Off);
    for end in 1..=data.len() {
        let got = stream.feed(&data[end - 1..end]).map(|v| v.cloned());
        let want = expected(&data[..end], PartialMode::Off);
        assert_eq!(got, want, "off prefix {end} of {data:?}");
    }
    let final_value = stream.value().cloned();
    if completes {
        assert_eq!(final_value, expected(data, PartialMode::Off).ok().flatten());
        // bytes after a complete root value are a trailing-characters error in off mode
        let mut stream = PartialJson::new(PartialMode::Off);
        stream.feed(data).unwrap();
        let err = stream.feed(b" x").unwrap_err();
        assert_eq!(err.error_type, JsonErrorType::TrailingCharacters);
    }
}

/// The public accessors track the stream: `bytes` is the full accumulated buffer and `mode` the
/// construction mode, while `value` mirrors the last successful `feed`.
#[test]
fn accessors_track_feeds() {
    let mut stream = PartialJson::new(PartialMode::TrailingStrings);
    assert!(matches!(stream.mode(), PartialMode::TrailingStrings));
    assert_eq!(stream.bytes(), b"");
    assert_eq!(stream.value().cloned(), None);
    stream.feed(br#"{"a": 1"#).unwrap();
    assert_eq!(stream.bytes(), br#"{"a": 1"#);
    assert_eq!(
        stream.value().cloned(),
        expected(br#"{"a": 1"#, PartialMode::TrailingStrings).ok().flatten()
    );
    stream.feed(br#"}"#).unwrap();
    assert_eq!(stream.bytes(), br#"{"a": 1}"#);
}

/// A trailing string and a growing number update the live leaf one byte at a time and match a
/// fresh parse of every prefix, exercising the in-place active-slot updates.
#[test]
fn tail_string_and_number_grow_in_place() {
    for mode in [PartialMode::On, PartialMode::TrailingStrings] {
        let doc = br#"{"s": "hello world", "n": 12345, "f": 0.680982}"#;
        let mut stream = PartialJson::new(mode);
        for end in 1..=doc.len() {
            let got = stream.feed(&doc[end - 1..end]).map(|v| v.cloned());
            assert_eq!(got, expected(&doc[..end], mode), "prefix {end}");
        }
    }
}

/// Escapes and multibyte UTF-8 landing across feed boundaries decode identically to a one-piece
/// parse, including the truncated valid prefix a trailing string exposes.
#[test]
fn escapes_and_utf8_across_feeds() {
    let docs: &[&[u8]] = &[
        br#"["a\nb", "c\"d", "e\\f"]"#,
        "\"caf\u{e9}\"".as_bytes(),
        b"[\"emoji \xf0\x9f\x92\xa9 end\"]",
        &[b'[', b'"', 0xc3, 0xa9, b'"', b',', b' ', b'"', 0xf0, 0x9f, 0x92, 0xa9, b'"', b']'],
    ];
    for doc in docs {
        for mode in [PartialMode::On, PartialMode::TrailingStrings] {
            check_cuts(doc, mode, 7, 1, 1);
            check_cuts(doc, mode, 11, 1, 3);
        }
    }
}

