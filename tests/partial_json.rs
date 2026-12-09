//! `PartialJson` must agree with a one-piece `JsonValue::parse_with_config` of everything fed
//! so far after every single `feed`, however the bytes are cut into chunks.

use jiter::{JsonError, JsonErrorType, JsonValue, PartialJson, PartialMode};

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

fn oracle(prefix: &[u8], mode: PartialMode) -> Result<Option<JsonValue<'static>>, JsonError> {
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
}

/// Cut points for `len` bytes: every `step` bytes, or random chunks of 1..=16 bytes.
fn cuts(len: usize, step: Option<usize>, seed: u64) -> Vec<usize> {
    let mut out = Vec::new();
    let mut at = 0;
    match step {
        Some(step) => {
            while at < len {
                at = (at + step).min(len);
                out.push(at);
            }
        }
        None => {
            let mut rng = Rng(seed | 1);
            while at < len {
                at = (at + 1 + (rng.next() % 16) as usize).min(len);
                out.push(at);
            }
        }
    }
    out
}

fn check(doc: &[u8], mode: PartialMode, cut: &[usize]) {
    check_inner(doc, mode, cut, &|| ());
}

fn check_inner(doc: &[u8], mode: PartialMode, cut: &[usize], dump: &dyn Fn()) {
    let mut stream = PartialJson::new(mode);
    let mut start = 0;
    let mut errored = false;
    for &end in cut {
        let got: Result<Option<JsonValue<'static>>, JsonError> = stream.feed(&doc[start..end]).map(|v| v.cloned());
        let want = oracle(&doc[..end], mode);
        if got != want {
            dump();
        }
        assert_eq!(
            got,
            want,
            "mode {mode:?} after byte {end} (chunk {:?})",
            &doc[start..end.min(start + 40)]
        );
        errored |= got.is_err();
        // `value()` mirrors the last feed
        assert_eq!(stream.value().cloned(), got.ok().flatten());
        start = end;
    }
    if !errored {
        assert_eq!(stream.bytes(), &doc[..cut.last().copied().unwrap_or(0)]);
    }
}

fn check_all(doc: &[u8]) {
    for mode in [PartialMode::On, PartialMode::TrailingStrings, PartialMode::Off] {
        check(doc, mode, &cuts(doc.len(), Some(1), 0));
        check(doc, mode, &cuts(doc.len(), Some(3), 0));
        check(doc, mode, &cuts(doc.len(), None, 7));
        check(doc, mode, &cuts(doc.len(), None, 8));
        check(doc, mode, &[doc.len()]);
    }
}

#[test]
fn scalars() {
    for doc in [
        br#"1"#.as_slice(),
        br#"123456"#.as_slice(),
        br#"-12"#.as_slice(),
        br#"1.5"#.as_slice(),
        br#"1e10"#.as_slice(),
        br#"1.5e-3"#.as_slice(),
        br#"0.1"#.as_slice(),
        br#"123456789012345678901234567890"#.as_slice(),
        br#"true"#.as_slice(),
        br#"false"#.as_slice(),
        br#"null"#.as_slice(),
        br#""string""#.as_slice(),
        br#""esc\nap\u0041e""#.as_slice(),
        br#"  [1, 2, 3]  "#.as_slice(),
        br#"{"a": 1}"#.as_slice(),
    ] {
        check_all(doc);
    }
}

#[test]
fn containers() {
    check_all(br#"["string", true, null, 1, "foo"#);
    check_all(br#"{"a": "value", "b": true, "c": false, "d": null, "e": 1, "f": 2.22, "g": ["#);
    check_all(br#"[[], {}, [[]], {"a": {}}]"#);
    check_all(br#"{"a": [1, {"b": [2, {"c": []}]}, 3], "d": {"e": {"f": null}}}"#);
    check_all(b"[  1  ,\t2\n,\r\n 3 ]");
    check_all(br#"["a","b","c","d"]"#);
    check_all(br#"[0, -1, 1.5, 1e10, 1.5e-3, 123456789012345678901234567890, 0.1]"#);
}

#[test]
fn strings() {
    check_all(br#""hello world""#);
    check_all(br#""line one\nline two\ttab\"quote\"\\backslash\/slash""#);
    check_all("\"unicode Aé中😀\"".as_bytes());
    check_all(br#""\u0041\u00e9\u4e2d\ud83d\ude00""#);
    check_all(br#""\uD83D\uDE00 paired""#);
    check_all(br#"["a", "b\u0041", "c\n"]"#);
    check_all(br#"{"key\n": "value\t", "k\u0041": "v"}"#);
    check_all(br#"["end with backslash at some point\\"]"#);
    // a long string, mostly to exercise chunk boundaries inside escapes and multi-byte chars
    let mut long = String::from(r#"{"text": ""#);
    for i in 0..200 {
        long.push_str(match i % 5 {
            0 => "plain text ",
            1 => "with\\nescape ",
            2 => "unicode é中😀 ",
            3 => "\\u0041\\ud83d\\ude00 ",
            _ => "more text here ",
        });
    }
    long.push_str("\"}");
    check_all(long.as_bytes());
}

#[test]
fn errors() {
    for doc in [
        br#"x"#.as_slice(),
        br#"trx"#.as_slice(),
        br#"nulx"#.as_slice(),
        br#"falsx"#.as_slice(),
        br#"[1,]"#.as_slice(),
        br#"{"a":1,}"#.as_slice(),
        br#"{"a" 1}"#.as_slice(),
        br#"{"a":1 "b":2}"#.as_slice(),
        br#"[1 2]"#.as_slice(),
        br#"{"a":1]"#.as_slice(),
        br#"[1}"#.as_slice(),
        br#"["a\zb"]"#.as_slice(),
        br#"["a\u12x4"]"#.as_slice(),
        br#"["a\uD83Dx"]"#.as_slice(),
        br#"["a\uD83D"]"#.as_slice(),
        br#"["a\uDE00"]"#.as_slice(),
        br#"{1: 2}"#.as_slice(),
        br#"{"a": ]"#.as_slice(),
        br#"[]]"#.as_slice(),
        br#"["a","b"#.as_slice(),
        b"[\"a\xc3\xa9\xffb\"]".as_slice(),
        "[\"a\x01b\"]".as_bytes(),
        "[\"a\nb\"]".as_bytes(),
        "\u{feff}[]".as_bytes(),
        br#"[01]"#.as_slice(),
        br#"[1.]"#.as_slice(),
        br#"[1e]"#.as_slice(),
        br#"[-]"#.as_slice(),
        br#"[--1]"#.as_slice(),
        br#"Infinity"#.as_slice(),
        br#"NaN"#.as_slice(),
        br#"[-Infinity]"#.as_slice(),
        br#"{"a":1}x"#.as_slice(),
        br#"[1] x"#.as_slice(),
        br#"1,"#.as_slice(),
    ] {
        check_all(doc);
    }
}

#[test]
fn errors_stick() {
    // once a real error is reported, every later feed returns it
    for doc in [br#"[1,]xxxx"#.as_slice(), br#"["a\z"#
        .as_slice(), br#"{"a" 1}   "#
        .as_slice(), b"[\"a\xff\"]".as_slice()] {
        for mode in [PartialMode::On, PartialMode::TrailingStrings, PartialMode::Off] {
            let mut stream = PartialJson::new(mode);
            let mut first_err: Option<JsonError> = None;
            for i in 1..=doc.len() {
                let r = stream.feed(&doc[i - 1..i]).map(|v| v.cloned());
                match (&r, &first_err) {
                    (Err(e), None) => first_err = Some(e.clone()),
                    (Err(e), Some(want)) => assert_eq!(e, want, "error changed after byte {i}"),
                    (Ok(_), Some(want)) => panic!("error {want:?} did not stick at byte {i}"),
                    (Ok(_), None) => {}
                }
            }
            assert!(first_err.is_some(), "{doc:?} should error");
        }
    }
}

#[test]
fn deep_nesting() {
    for depth in [198, 199, 200, 201, 202, 250] {
        let mut doc = vec![b'['; depth];
        doc.extend_from_slice(b"1");
        doc.extend(std::iter::repeat_n(b']', depth));
        check_all(&doc);

        let mut doc = Vec::new();
        for i in 0..depth {
            doc.extend_from_slice(format!(r#"{{"k{i}":"#).as_bytes());
        }
        doc.extend_from_slice(b"1");
        doc.extend(std::iter::repeat_n(b'}', depth));
        check_all(&doc);
    }
}

#[test]
fn number_growth_and_vanishing() {
    check_all(br#"[12]"#);
    check_all(br#"[1e5]"#);
    check_all(br#"[1.5e-10]"#);
    check_all(br#"{"a": 123}"#);
    check_all(br#"{"a": 1e5, "b": 2}"#);
    check_all(br#"[123456789012345678901234567890123456789]"#);
    check_all(br#"[-123.456e+7]"#);
}

#[test]
fn bench_files() {
    for path in ["./benches/pass1.json", "./benches/medium_response.json"] {
        let doc = std::fs::read(path).unwrap();
        check_all(&doc);
    }
}

#[test]
fn recorded_tool_calls() {
    // shapes LLM tool-call arguments actually have
    let edit = format!(
        r#"{{"file_path": "/src/main.py", "old_string": "{}", "new_string": "{}"}}"#,
        "def foo(x):\n    return x * 2\n".repeat(50),
        "def foo(x):\n    # éè😀 comment\n    return x * 3\n".repeat(60),
    );
    check_all(edit.as_bytes());

    let mut results = String::from(r#"{"query": "rust json parser", "results": ["#);
    for i in 0..50 {
        if i > 0 {
            results.push(',');
        }
        results.push_str(&format!(
            r#"{{"id": {i}, "title": "Result {i}", "url": "https://example.com/{i}", "score": 0.{i:02}, "tags": ["a", "b"]}}"#
        ));
    }
    results.push_str("]}");
    check_all(results.as_bytes());
}

/// Random documents (valid and not), random cuts: the state machine against the oracle.
#[test]
fn fuzz_against_oracle() {
    let mut rng = Rng(0x5eed);
    for case in 0..500 {
        let doc = random_doc(&mut rng);
        for mode in [PartialMode::On, PartialMode::TrailingStrings, PartialMode::Off] {
            let dump = || eprintln!("doc: {:?}", String::from_utf8_lossy(&doc).escape_default());
            check_inner(&doc, mode, &cuts(doc.len(), Some(1), 0), &dump);
            check_inner(&doc, mode, &cuts(doc.len(), Some(3), 0), &dump);
            check_inner(&doc, mode, &cuts(doc.len(), None, case), &dump);
            check_inner(&doc, mode, &cuts(doc.len(), None, case + 1), &dump);
        }
    }
}

fn random_doc(rng: &mut Rng) -> Vec<u8> {
    let mut out = Vec::new();
    random_value(rng, &mut out, 0);
    out
}

fn random_value(rng: &mut Rng, out: &mut Vec<u8>, depth: usize) {
    // occasionally inject garbage instead of a value
    if rng.next().is_multiple_of(23) {
        let garbage: &[&[u8]] = &[b"]", b"}", b",", b"tru", b"\x01", b"\xff", b"\\", b"\"\"", b":", b"1e", b"[", b"{", b"\"a"];
        out.extend_from_slice(garbage[(rng.next() as usize) % garbage.len()]);
        return;
    }
    match rng.next() % 10 {
        0 => out.extend_from_slice(if rng.next().is_multiple_of(2) { b"true" } else { b"false" }),
        1 => out.extend_from_slice(b"null"),
        2 => {
            // numbers, sometimes odd ones
            let nums: &[&[u8]] = &[b"0", b"-1", b"123", b"1.5", b"1e3", b"-2.5e-2", b"123456789012345678901234567890", b"0.1", b"01", b"1.", b"1e", b"-"];
            out.extend_from_slice(nums[(rng.next() as usize) % nums.len()]);
        }
        3..=5 => {
            out.push(b'"');
            let pieces: &[&[u8]] = &[
                b"abc",
                "é中😀".as_bytes(),
                b"\\n\\t\\\"\\\\",
                b"\\u0041\\u00e9",
                b"\\ud83d\\ude00",
                b"\\x",
                b"\\u12",
                b"\xe4\xb8",
                b"\x01",
                b"a b c d e f g h i j k l m n o p",
            ];
            for _ in 0..rng.next() % 4 {
                out.extend_from_slice(pieces[(rng.next() as usize) % pieces.len()]);
            }
            out.push(b'"');
        }
        _ if depth < 4 => {
            if rng.next().is_multiple_of(2) {
                out.push(b'[');
                for i in 0..rng.next() % 5 {
                    if i > 0 {
                        out.push(b',');
                    }
                    random_value(rng, out, depth + 1);
                }
                out.push(b']');
            } else {
                out.push(b'{');
                for i in 0..rng.next() % 5 {
                    if i > 0 {
                        out.push(b',');
                    }
                    random_value(rng, out, 4); // keys are short strings or garbage
                    out.push(b':');
                    random_value(rng, out, depth + 1);
                }
                out.push(b'}');
            }
        }
        _ => out.extend_from_slice(b"0"),
    }
}
