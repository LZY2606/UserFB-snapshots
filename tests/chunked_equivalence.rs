//! Differential regression tests for the streaming (`read_event_into`) path.
//!
//! The same document is parsed once from a single `&str` (the reference path
//! used by `Reader::from_str` / `read_event`) and once through a
//! `BufReader` whose underlying `read` hands out tiny random/fixed chunks,
//! optionally failing with `Interrupted`. The traced event sequence plus
//! `buffer_position()` after every event and the error text /
//! `error_position()` must be identical for every configuration and cut
//! pattern, including malformed documents.

use std::io::{self, BufReader, Read};

use quick_xml::events::Event;
use quick_xml::reader::{Config, Reader};

/// Hands out 1..=`max` bytes per `read`, with an optional simulated EINTR.
struct Trickle<'a> {
    data: &'a [u8],
    state: u64,
    max: usize,
    interrupt_every: u64,
    reads: u64,
}

impl<'a> Trickle<'a> {
    fn new(data: &'a [u8], seed: u64, max: usize, interrupt_every: u64) -> Self {
        Self {
            data,
            state: seed | 1,
            max: max.max(1),
            interrupt_every,
            reads: 0,
        }
    }
}

impl Read for Trickle<'_> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        self.reads += 1;
        if self.interrupt_every != 0 && self.reads % self.interrupt_every == 0 {
            return Err(io::Error::new(
                io::ErrorKind::Interrupted,
                "simulated interrupted read",
            ));
        }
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

fn describe(event: &Event<'_>) -> String {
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

#[derive(Clone, Copy)]
struct Cfg {
    name: &'static str,
    expand: bool,
    trim: bool,
    dangling: bool,
    check_end_names: bool,
    check_comments: bool,
}

const CONFIGS: &[Cfg] = &[
    Cfg {
        name: "default",
        expand: false,
        trim: false,
        dangling: false,
        check_end_names: true,
        check_comments: false,
    },
    Cfg {
        name: "expand",
        expand: true,
        trim: false,
        dangling: false,
        check_end_names: true,
        check_comments: false,
    },
    Cfg {
        name: "trim",
        expand: false,
        trim: true,
        dangling: false,
        check_end_names: true,
        check_comments: false,
    },
    Cfg {
        name: "dangling",
        expand: false,
        trim: false,
        dangling: true,
        check_end_names: true,
        check_comments: false,
    },
    Cfg {
        name: "expand+trim+dangling",
        expand: true,
        trim: true,
        dangling: true,
        check_end_names: true,
        check_comments: false,
    },
    Cfg {
        name: "no-end-check",
        expand: true,
        trim: false,
        dangling: true,
        check_end_names: false,
        check_comments: false,
    },
    Cfg {
        name: "check-comments",
        expand: false,
        trim: false,
        dangling: false,
        check_end_names: true,
        check_comments: true,
    },
];

fn configure(config: &mut Config, cfg: &Cfg) {
    config.expand_empty_elements = cfg.expand;
    config.trim_text_start = cfg.trim;
    config.trim_text_end = cfg.trim;
    config.allow_dangling_amp = cfg.dangling;
    config.check_end_names = cfg.check_end_names;
    config.check_comments = cfg.check_comments;
}

/// Traces the whole-string reference path (`Reader::from_str` + `read_event`).
fn reference(xml: &str, cfg: &Cfg) -> Vec<String> {
    let mut reader = Reader::from_str(xml);
    configure(reader.config_mut(), cfg);
    let mut trace = Vec::new();
    loop {
        match reader.read_event() {
            Ok(Event::Eof) => {
                trace.push("Eof".to_string());
                break;
            }
            Ok(event) => trace.push(format!(
                "{} @{}",
                describe(&event),
                reader.buffer_position()
            )),
            Err(error) => {
                trace.push(format!("Err({error}) @{}", reader.error_position()));
                if !matches!(error, quick_xml::Error::IllFormed(_)) {
                    break;
                }
            }
        }
    }
    trace
}

/// Traces the chunked streaming path (`read_event_into` with reused buffer).
fn streamed(
    xml: &[u8],
    cfg: &Cfg,
    seed: u64,
    max_chunk: usize,
    interrupt_every: u64,
) -> Vec<String> {
    let source = Trickle::new(xml, seed, max_chunk, interrupt_every);
    let mut reader = Reader::from_reader(BufReader::with_capacity(8 * 1024, source));
    configure(reader.config_mut(), cfg);
    let mut trace = Vec::new();
    let mut buf = Vec::new();
    loop {
        match reader.read_event_into(&mut buf) {
            Ok(Event::Eof) => {
                trace.push("Eof".to_string());
                break;
            }
            Ok(event) => trace.push(format!(
                "{} @{}",
                describe(&event),
                reader.buffer_position()
            )),
            Err(error) => {
                trace.push(format!("Err({error}) @{}", reader.error_position()));
                if !matches!(error, quick_xml::Error::IllFormed(_)) {
                    break;
                }
            }
        }
        buf.clear();
    }
    trace
}

fn assert_equivalent(
    xml: &str,
    cfg: &Cfg,
    seed: u64,
    max_chunk: usize,
    interrupt_every: u64,
    label: &str,
) {
    let expected = reference(xml, cfg);
    let got = streamed(xml.as_bytes(), cfg, seed, max_chunk, interrupt_every);
    assert_eq!(
        got,
        expected,
        "chunking mismatch\n  document (first 200 chars): {:?}\n  config: {}\n  strategy: {label} seed={seed} max={max_chunk} interrupt={interrupt_every}\n",
        xml.chars().take(200).collect::<String>(),
        cfg.name,
    );
}

fn strategies() -> Vec<(u64, usize, u64, &'static str)> {
    vec![
        (1, 1, 0, "byte-at-a-time"),
        (2, 2, 0, "random-1..2"),
        (3, 3, 0, "random-1..3"),
        (7, 7, 0, "random-1..7"),
        (11, 16, 0, "random-1..16"),
        (23, 64, 0, "random-1..64-seed23"),
        (42, 64, 0, "random-1..64-seed42"),
        (7, 64, 7, "random-1..64-with-eintr"),
        (99, 3, 5, "random-1..3-with-eintr"),
    ]
}

const EDGE_DOCUMENTS: &[&str] = &[
    r#"<root/>"#,
    r#"<a t="count(item) > 3" z='latency > 120ms'>text</a>"#,
    r#"<a b="/>" c='/>'/>"#,
    "text &amp; &#x41; &#65; and dangling & and &bad; and &#xZZ;",
    r#"<a t="unclosed quote>next"#,
    r#"<a t='unclosed single>next"#,
    r#"<a b="1" c="unclosed"#,
    r#"<a></b>"#,
    r#"<a><b></a></b>"#,
    r#"</orphan>"#,
    r#"<a><a></a></a>"#,
    r#"<!-- comment with > inside -->"#,
    r#"<!-- bad -- comment -->"#,
    r#"<![CDATA[abc]]>"#,
    r#"<?pi data ?>"#,
    r#"<?xml version="1.0"?>"#,
    r#"<!DOCTYPE root [<!ELEMENT root ANY>]><root/>"#,
    "<a>   trimmed?   </a>",
    "<a>multibyte: 审表订计知 € 🎉</a>",
    "",
    "<",
    "a&",
    "a&#x41;",
    r#"<a attr="" attr2=''></a>"#,
];

#[test]
fn edge_documents_match_under_all_chunkings_and_configs() {
    for xml in EDGE_DOCUMENTS {
        for cfg in CONFIGS {
            for (seed, max, intr, label) in strategies() {
                assert_equivalent(xml, cfg, seed, max, intr, label);
            }
        }
    }
}

#[test]
fn provided_data_files_match_under_adversarial_chunkings() {
    let manifest = env!("CARGO_MANIFEST_DIR");
    for rel in ["examples/data/report.xsl", "examples/data/updates.atom"] {
        let path = std::path::Path::new(manifest).join(rel);
        let xml = std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("read {path:?}: {e}"));
        for cfg in CONFIGS {
            for (seed, max, intr, label) in strategies() {
                assert_equivalent(&xml, cfg, seed, max, intr, label);
            }
        }
    }
}

#[test]
fn byte_by_byte_matches_for_long_quoted_attributes() {
    // The original failure mode: a `>` inside a quoted attribute value must
    // not terminate the tag when the quote opened in an earlier chunk.
    let xml = concat!(
        r#"<xsl:if test="count(item) > 3" title="a > b > c">"#,
        "body &#x636E; &quot; tail",
        r#"</xsl:if>"#
    );
    for cfg in CONFIGS {
        assert_equivalent(xml, cfg, 1, 1, 0, "byte-at-a-time");
        assert_equivalent(xml, cfg, 5, 1, 0, "byte-at-a-time-seed");
        assert_equivalent(xml, cfg, 9, 64, 3, "random-with-eintr");
    }
}
