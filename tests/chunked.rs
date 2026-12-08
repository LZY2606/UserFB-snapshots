//! Differential test: parsing JSON in one piece must produce exactly the same
//! events, values, `parsed_bytes()` values and errors as pushing the same
//! bytes through a `PushJsonFeeder` in arbitrarily sized chunks.

use actson::feeder::{JsonFeeder, PushJsonFeeder, SliceJsonFeeder};
use actson::options::JsonParserOptionsBuilder;
use actson::{JsonEvent, JsonParser};

#[derive(Debug, PartialEq)]
enum Item {
    Event(JsonEvent, usize, Option<String>),
    Error(String, usize),
}

/// Record every event together with the current value and the number of
/// bytes parsed so far. `refill` is called whenever the parser needs more
/// input.
fn record<T: JsonFeeder>(parser: &mut JsonParser<T>, mut refill: impl FnMut(&mut T)) -> Vec<Item> {
    let mut out = Vec::new();
    loop {
        match parser.next_event() {
            Ok(Some(JsonEvent::NeedMoreInput)) => refill(&mut parser.feeder),
            Ok(Some(e)) => {
                let value = match e {
                    JsonEvent::FieldName
                    | JsonEvent::ValueString
                    | JsonEvent::ValueInt
                    | JsonEvent::ValueFloat => Some(parser.current_str().unwrap().to_string()),
                    _ => None,
                };
                out.push(Item::Event(e, parser.parsed_bytes(), value));
            }
            Ok(None) => return out,
            Err(e) => {
                out.push(Item::Error(e.to_string(), parser.parsed_bytes()));
                return out;
            }
        }
    }
}

fn parser<T: JsonFeeder>(feeder: T, streaming: bool) -> JsonParser<T> {
    JsonParser::new_with_options(
        feeder,
        JsonParserOptionsBuilder::default()
            .with_streaming(streaming)
            .build(),
    )
}

/// Parse `json` in one piece
fn whole(json: &[u8], streaming: bool) -> Vec<Item> {
    record(&mut parser(SliceJsonFeeder::new(json), streaming), |_| {})
}

/// Push `json` through a `PushJsonFeeder` in chunks of the given sizes
fn chunked(json: &[u8], streaming: bool, chunks: &[usize]) -> Vec<Item> {
    let mut i = 0;
    let mut next = 0;
    record(&mut parser(PushJsonFeeder::new(), streaming), |feeder| {
        let size = chunks[next % chunks.len()];
        next += 1;
        let end = (i + size).min(json.len());
        i += feeder.push_bytes(&json[i..end]);
        if i == json.len() {
            feeder.done();
        }
    })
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

/// Assert that whole and chunked parsing agree for byte-by-byte feeding, for
/// every two- and three-chunk split and for random chunk sizes
fn assert_equiv(json: &str, streaming: bool) {
    let json = json.as_bytes();
    let expected = whole(json, streaming);

    // byte by byte
    assert_eq!(
        expected,
        chunked(json, streaming, &[1]),
        "byte-by-byte mismatch for {json:?} (streaming={streaming})"
    );

    // every two-chunk split
    for cut in 1..json.len() {
        assert_eq!(
            expected,
            chunked(json, streaming, &[cut, json.len() - cut]),
            "two-chunk split at {cut} mismatch for {json:?} (streaming={streaming})"
        );
    }

    // every three-chunk split
    for cut1 in 1..json.len() {
        for cut2 in cut1 + 1..json.len() {
            assert_eq!(
                expected,
                chunked(json, streaming, &[cut1, cut2 - cut1, json.len() - cut2]),
                "three-chunk split at {cut1},{cut2} mismatch for {json:?} (streaming={streaming})"
            );
        }
    }

    // random chunk sizes between 1 and 16 bytes
    for seed in 1..10 {
        let mut rng = Rng(seed);
        let chunks: Vec<usize> = (0..64).map(|_| 1 + (rng.next() % 16) as usize).collect();
        assert_eq!(
            expected,
            chunked(json, streaming, &chunks),
            "random chunking (seed {seed}) mismatch for {json:?} (streaming={streaming})"
        );
    }
}

/// Assert equivalence in both regular and streaming mode
fn assert_equiv_both(json: &str) {
    assert_equiv(json, false);
    assert_equiv(json, true);
}

#[test]
fn numbers() {
    for json in [
        "0", "-0", "1", "-1", "42", "123456789", "0.5", "-0.5", "3.14159",
        "1e3", "1E3", "1e+3", "1e-3", "1.5e10", "-2.5E-10", "0e0", "0.0",
        "12345678901234567890123456789012345678901234567890",
        "0.123456789012345678901234567890123456789012345678901234567890",
        "1.7976931348623157e308",
    ] {
        assert_equiv_both(json);
    }
}

#[test]
fn invalid_numbers() {
    for json in [
        "01", "-01", "1.", ".5", "1e", "1e+", "1e-", "--1", "1.2.3", "+5",
        "0x1", "1..2", "1ee2", "1e++2", "-", "1.5e", "00", "0.5.5", "1e1e1",
    ] {
        assert_equiv_both(json);
    }
}

#[test]
fn literals() {
    for json in ["true", "false", "null"] {
        assert_equiv_both(json);
    }
}

#[test]
fn invalid_literals() {
    for json in [
        "tru", "truex", "tRue", "fals", "falsex", "falsesh", "nul", "nulL",
        "nullx", "nulll", "t", "f", "n", "truefalse",
    ] {
        assert_equiv_both(json);
    }
}

#[test]
fn strings() {
    for json in [
        r#""hello""#,
        r#""esc \" \\ \/ \b \f \n \r \t""#,
        r#""unicode Aé文""#,
        r#""\u0041\u00e9""#,
        r#""surrogate 𝄞""#,
        r#""numberish 123.5e4""#,
    ] {
        assert_equiv_both(json);
    }
}

#[test]
fn invalid_strings() {
    for json in [
        "\"abc", "\"a\\x\"", "\"\\u12\"", "\"\\uZZZZ\"", "\"a\x01b\"",
        "\"\\uD800\\uD800\"", "\"\\uDC00\"",
    ] {
        assert_equiv_both(json);
    }
}

#[test]
fn structures() {
    for json in [
        "[]", "{}", "[1,2,3]", "[1,[2,[3,[4]]]]", r#"{"a":1}"#,
        r#"{"a":1,"b":[2,3.5,-4e2],"c":{"d":null,"e":true}}"#,
        "[0.5,-1.25e3,42]", r#"[[[["deep"]]]]"#, "[true,false,null]",
        " [ 1 , 2 ] ", r#"{"a": [1, 2], "b": {"c": 3.5}}"#,
    ] {
        assert_equiv_both(json);
    }
}

#[test]
fn invalid_structures() {
    for json in [
        "[1,]", "[,1]", "{]", "[}", r#"{"a"}"#, r#"{"a":}"#, r#"{"a":1,}"#,
        "[1 2]", "[1,,2]", "{", "[", "}", "]", "}", "[1,2", r#"{"a":1"#,
        "1]", "1}", "nonsense", "\"str\"x",
    ] {
        assert_equiv_both(json);
    }
}

#[test]
fn top_level_values() {
    // A single top-level value followed by trailing garbage or a second
    // value (an error in regular mode, a stream in streaming mode)
    for json in ["1 2", "1 2 3", "0.5 3", "1-2", "1,2", "true false", "12true"] {
        assert_equiv_both(json);
    }
}

#[test]
fn streaming() {
    for json in [
        "1 2 3 4 5",
        "[1,2,3][4,5,6]{\"key\":\"value\"} 7 8 9",
        "\"a\"\"b\"[1,2,3]{\"key\":\"value\"}",
        "1.5-2.5 3e4-5",
        "truefalse null nulltrue",
        "0.123456789012345678901234567890 2.5",
        "12345678901234567890123456789012345678901234567890 42",
    ] {
        assert_equiv(json, true);
    }
}

#[test]
fn invalid_streaming() {
    for json in ["1 01", "1 2 x", "[1] [2", "1.5 2.", "true tru"] {
        assert_equiv(json, true);
    }
}

#[test]
fn whitespace_and_control() {
    for json in [
        "  1  ", "\t[1,\n2]\r\n", " \t\r\n42 \t\r\n",
    ] {
        assert_equiv_both(json);
    }
    // non-whitespace control characters are illegal everywhere
    for json in ["\x011", "1\x02", "[\x03]", " \x04 ", "1.5\x05"] {
        assert_equiv_both(json);
    }
}
