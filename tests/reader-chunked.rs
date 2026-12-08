//! Equivalence tests between parsing a document in one piece with
//! `Reader::from_str` and parsing it through a `BufReader` whose underlying
//! stream delivers bytes in arbitrarily small pieces (one byte at a time, fixed
//! small blocks, random blocks, or blocks interrupted by `Interrupted` errors).
//!
//! For every document, configuration and delivery pattern the complete event
//! sequence, the `buffer_position()` after each event and, on errors, the
//! error content and `error_position()` must match exactly.

use std::io::{self, BufReader, Read};

use quick_xml::events::Event;
use quick_xml::reader::Reader;

/// Drives an inner slice, handing out at most `max` bytes per successful read.
/// `max == 1` gives byte-by-byte delivery.
struct FixedChunks<'a> {
    data: &'a [u8],
    max: usize,
}

impl Read for FixedChunks<'_> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if self.data.is_empty() {
            return Ok(0);
        }
        let n = self.max.min(out.len()).min(self.data.len());
        out[..n].copy_from_slice(&self.data[..n]);
        self.data = &self.data[n..];
        Ok(n)
    }
}

/// xorshift-based random delivery, mirroring the `chunked_replay` example.
struct RandomChunks<'a> {
    data: &'a [u8],
    state: u64,
    max: usize,
}

impl Read for RandomChunks<'_> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if self.data.is_empty() {
            return Ok(0);
        }
        self.state ^= self.state << 13;
        self.state ^= self.state >> 7;
        self.state ^= self.state << 17;
        let want = 1 + (self.state % self.max as u64) as usize;
        let n = want.min(out.len()).min(self.data.len());
        out[..n].copy_from_slice(&self.data[..n]);
        self.data = &self.data[n..];
        Ok(n)
    }
}

/// Wraps a chunk reader and periodically returns `Interrupted` without
/// consuming any bytes, exactly as a socket-facing read can.
struct InterruptedChunks<R> {
    inner: R,
    calls: u64,
    every: u64,
}

impl<R: Read> Read for InterruptedChunks<R> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        self.calls += 1;
        if self.every != 0 && self.calls % self.every == 0 {
            return Err(io::Error::new(io::ErrorKind::Interrupted, "spurious EINTR"));
        }
        self.inner.read(out)
    }
}

/// Delivers bytes in exactly the chunk sizes listed in `sizes` (in order).
/// Used by the exhaustive tests to reproduce a specific partitioning.
struct ChunkList<'a> {
    data: &'a [u8],
    sizes: std::slice::Iter<'a, usize>,
}

impl Read for ChunkList<'_> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if self.data.is_empty() {
            return Ok(0);
        }
        let want = *self.sizes.next().unwrap_or(&1);
        let n = want.min(out.len()).min(self.data.len());
        out[..n].copy_from_slice(&self.data[..n]);
        self.data = &self.data[n..];
        Ok(n)
    }
}

fn describe(event: &Event) -> String {
    match event {
        Event::Start(e) => format!("Start({:?})", &**e),
        Event::End(e) => format!("End({:?})", &**e),
        Event::Empty(e) => format!("Empty({:?})", &**e),
        Event::Text(e) => format!("Text({:?})", &**e),
        Event::CData(e) => format!("CData({:?})", &**e),
        Event::Comment(e) => format!("Comment({:?})", &**e),
        Event::Decl(e) => format!("Decl({:?})", &**e),
        Event::PI(e) => format!("PI({:?})", &**e),
        Event::DocType(e) => format!("DocType({:?})", &**e),
        Event::GeneralRef(e) => format!("GeneralRef({:?})", &**e),
        Event::Eof => "Eof".to_string(),
    }
}

type Record = String;

fn record<R>(reader: &Reader<R>, result: &quick_xml::Result<Event>) -> Record {
    match result {
        Ok(e) => format!("{} @{}", describe(e), reader.buffer_position()),
        Err(e) => format!("Err({e}) @{}", reader.error_position()),
    }
}

/// Parses the whole document from memory with the given configuration.
fn reference(xml: &str, configure: fn(&mut quick_xml::reader::Config)) -> Vec<Record> {
    let mut reader = Reader::from_str(xml);
    configure(reader.config_mut());
    let mut out = Vec::new();
    loop {
        let result = reader.read_event();
        let stop = matches!(&result, Err(e) if !matches!(e, quick_xml::Error::IllFormed(_)));
        out.push(record(&reader, &result));
        if stop || matches!(result, Ok(Event::Eof)) {
            break;
        }
    }
    out
}

/// Parses the document through a buffered stream with the same configuration.
fn streamed<R: Read>(
    source: R,
    capacity: usize,
    configure: fn(&mut quick_xml::reader::Config),
) -> Vec<Record> {
    let mut reader = Reader::from_reader(BufReader::with_capacity(capacity, source));
    configure(reader.config_mut());
    let mut buf = Vec::new();
    let mut out = Vec::new();
    loop {
        let result = reader.read_event_into(&mut buf);
        let stop = matches!(&result, Err(e) if !matches!(e, quick_xml::Error::IllFormed(_)));
        out.push(record(&reader, &result));
        if stop || matches!(result, Ok(Event::Eof)) {
            break;
        }
        buf.clear();
    }
    out
}

fn cfg_default(_: &mut quick_xml::reader::Config) {}

fn cfg_expand(c: &mut quick_xml::reader::Config) {
    c.expand_empty_elements = true;
}

fn cfg_trim(c: &mut quick_xml::reader::Config) {
    c.trim_text(true);
}

fn cfg_dangling(c: &mut quick_xml::reader::Config) {
    c.allow_dangling_amp = true;
}

fn cfg_all(c: &mut quick_xml::reader::Config) {
    c.expand_empty_elements = true;
    c.trim_text(true);
    c.allow_dangling_amp = true;
}

/// Well-formed and malformed documents exercising markup split across windows,
/// quoted attribute values containing `>`, references, multibyte text and the
/// error cases listed in the task.
const DOCUMENTS: &[&str] = &[
    // Empty / text only
    "",
    "plain text without markup",
    "\u{feff}text with a BOM",
    // Basic structure, including `>` inside quoted attribute values
    r#"<root attr="a > b" attr2='x > y'>text</root>"#,
    r#"<a test="count(item) > 3"><b label="latency > 120ms">x</b></a>"#,
    r#"<a test='single " quote'>mixed " quotes</a>"#,
    // Self-closing elements and expansion
    r#"<root><empty/><nested><x/></nested></root>"#,
    r#"<a x="1"/><b y='2'/>"#,
    // References in text, including at every possible window boundary
    "a &amp; b &#65; &#x42; &lt;end",
    "<r>entity &amp; split &#x5BA1; across &quot;blocks&quot;</r>",
    // Multibyte UTF-8 content
    "<r>\u{5BA1}\u{8BA1}\u{20AC} euro \u{1F600}</r>",
    // Comments, CDATA, PIs, DOCTYPE with internal subset
    "<r><!-- a -- b -- c --></r>",
    "<r><![CDATA[raw ]]> data & no < escape]]></r>",
    "<?xml version=\"1.0\"?><r><?pi with ?> ?></r>",
    "<!DOCTYPE root [<!ELEMENT root (a)*><!ATTLIST root id ID #IMPLIED>]><root/>",
    // Whitespace-heavy content for trim tests
    "<root>\n  <a>  x  </a>\t\n</root>",
    // Malformed: dangling ampersand
    "<a>x & y</a>",
    // Malformed: unclosed references
    "<a>&amp</a>",
    "<a>&#x41 no semicolon</a>",
    // Malformed: unclosed attribute quotes
    r#"<a b="unclosed > text</a>"#,
    "<a b='unclosed > text</a>",
    // Malformed: mismatched / unmatched end tags
    "<a></b>",
    "<a><b></a></b>",
    "<a></a></extra>",
    // Malformed: unclosed tag at EOF, quote state must survive to the end
    r#"<a><b attr="value with > inside"#,
    "<a><?pi never ends",
    "<a><!-- comment never ends",
    "<a><![CDATA[ cdata never ends",
    // Lone delimiters right at the start of a window
    "<a>&</a>",
    "<a>&;</a>",
    // Malformed bang markup and bang elements truncated at EOF (error paths
    // that leave staged bytes which must be cleaned up before the next read)
    "<a><!x></a>",
    "<!",
    "<!-",
    "<!DOCTYPE root [",
    "<a><!DOCTYPE",
    // References at the very end of the input
    "<a>&amp;",
    "<a>&amp;</a>",
    // Empty element immediately followed by text, repeatedly
    "<a><x/>t<x/>t<x/></a>",
    // Nested self-closing and quoted greater-than interleaved
    r#"<a><b c=">"><d/></b><e f='>'/></a>"#,
];

type ConfigFn = fn(&mut quick_xml::reader::Config);

fn configs() -> Vec<(&'static str, ConfigFn)> {
    vec![
        ("default", cfg_default),
        ("expand", cfg_expand),
        ("trim", cfg_trim),
        ("dangling", cfg_dangling),
        ("all", cfg_all),
    ]
}

#[test]
fn chunked_delivery_matches_whole_string() {
    let fixed_sizes = [1usize, 2, 3, 5, 7, 13];
    // Capacity 2 is smaller than any markup, so every multi-byte event must be
    // reassembled across many windows.
    let capacities = [2usize, 4, 16, 8192];

    for (di, xml) in DOCUMENTS.iter().enumerate() {
        for (cfg_name, configure) in configs() {
            let expected = reference(xml, configure);

            for &max in &fixed_sizes {
                for &cap in &capacities {
                    let source = FixedChunks {
                        data: xml.as_bytes(),
                        max,
                    };
                    let got = streamed(source, cap, configure);
                    assert_eq!(
                        got, expected,
                        "doc #{di} cfg={cfg_name} fixed={max} cap={cap}"
                    );
                }
            }

            for seed in 1u64..=6 {
                let source = RandomChunks {
                    data: xml.as_bytes(),
                    state: seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1,
                    max: 64,
                };
                let got = streamed(source, 16, configure);
                assert_eq!(got, expected, "doc #{di} cfg={cfg_name} random seed={seed}");
            }

            for every in [2u64, 3, 5] {
                let inner = FixedChunks {
                    data: xml.as_bytes(),
                    max: 4,
                };
                let source = InterruptedChunks {
                    inner,
                    calls: 0,
                    every,
                };
                let got = streamed(source, 16, configure);
                assert_eq!(
                    got, expected,
                    "doc #{di} cfg={cfg_name} interrupted every={every}"
                );
            }
        }
    }
}

#[test]
fn large_documents_byte_by_byte() {
    for path in ["examples/data/report.xsl", "examples/data/updates.atom"] {
        let xml = std::fs::read_to_string(path).unwrap();
        for (cfg_name, configure) in configs() {
            let expected = reference(&xml, configure);

            let source = FixedChunks {
                data: xml.as_bytes(),
                max: 1,
            };
            let got = streamed(source, 8192, configure);
            assert_eq!(got, expected, "{path} cfg={cfg_name} byte-by-byte");

            for seed in [1u64, 7, 42] {
                let source = RandomChunks {
                    data: xml.as_bytes(),
                    state: seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1,
                    max: 64,
                };
                let got = streamed(source, 8 * 1024, configure);
                assert_eq!(got, expected, "{path} cfg={cfg_name} random seed={seed}");
            }

            // Interrupted reads on a large document as well.
            let inner = FixedChunks {
                data: xml.as_bytes(),
                max: 3,
            };
            let source = InterruptedChunks {
                inner,
                calls: 0,
                every: 11,
            };
            let got = streamed(source, 1024, configure);
            assert_eq!(got, expected, "{path} cfg={cfg_name} interrupted");
        }
    }
}

/// Short documents that concentrate the tricky constructs (quoted `>`,
/// references, self-closing tags, malformed input) in very few bytes, so that
/// every possible way of splitting the byte stream can be enumerated.
const SHORT_DOCUMENTS: &[&str] = &[
    r#"<a b=">">x</a>"#,
    "<a/><!--c-->",
    "x&amp;y<z/>",
    "<a><b/></a>",
    "<a b='x>y'>",
    "&amp;&#65;",
    "<a>&</a>",
    "<a b=\"x",
    "</a><b>",
    "<a><?p ",
    "<!--c-->",
];

/// Exhaustively partitions each short document at every subset of its byte
/// boundaries. With at most 14 bytes there are at most 2^13 partitions, which
/// gives a deterministic (seed-independent) guarantee that no chunking of the
/// input can make the streamed parser diverge from the whole-string parser.
#[test]
fn exhaustive_partitions_match_whole_string() {
    for (di, xml) in SHORT_DOCUMENTS.iter().enumerate() {
        let len = xml.len();
        assert!(len <= 14, "keep the partition space small");

        for (cfg_name, configure) in configs() {
            let expected = reference(xml, configure);

            for mask in 0u32..(1 << (len - 1).max(1)) {
                // Translate the bit mask into concrete chunk lengths: bit `i`
                // set means a boundary between byte `i` and `i + 1`.
                let mut sizes = Vec::new();
                let mut start = 0;
                for i in 0..len.saturating_sub(1) {
                    if mask & (1 << i) != 0 {
                        sizes.push(i + 1 - start);
                        start = i + 1;
                    }
                }
                sizes.push(len - start);

                for cap in [3usize, 16] {
                    let source = ChunkList {
                        data: xml.as_bytes(),
                        sizes: sizes.iter(),
                    };
                    let got = streamed(source, cap, configure);
                    assert_eq!(
                        got, expected,
                        "doc #{di} ({xml}) cfg={cfg_name} mask={mask:b} cap={cap} sizes={sizes:?}"
                    );
                }
            }
        }
    }
}

