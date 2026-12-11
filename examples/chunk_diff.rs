//! Exhaustive-ish differential check: the streaming `read_event_into` path
//! must produce exactly the same traced event/error sequence and positions as
//! `Reader::from_str` + `read_event` for every chunking strategy and parser
//! configuration, including malformed documents and `Interrupted` reads.
//!
//! Run: `cargo run --release --example chunk_diff`

use std::io::{self, BufReader, Read};

use quick_xml::events::Event;
use quick_xml::reader::{Config, Reader};

/// A source that hands out bytes according to a deterministic chunk plan.
struct Chunked<'a> {
    data: &'a [u8],
    /// Remaining chunk sizes, consumed in order. If empty, use `fallback`.
    plan: Vec<usize>,
    plan_idx: usize,
    /// Xorshift state for random chunks when `plan` is exhausted.
    state: u64,
    max_chunk: usize,
    /// If true, every `interrupt_every`-th read returns Interrupted first.
    interrupt: bool,
    reads: u64,
}

impl<'a> Chunked<'a> {
    fn fixed(data: &'a [u8], n: usize) -> Self {
        Self {
            data,
            plan: Vec::new(),
            plan_idx: 0,
            state: 1,
            max_chunk: n.max(1),
            interrupt: false,
            reads: 0,
        }
    }

    fn random(data: &'a [u8], seed: u64, max_chunk: usize, interrupt: bool) -> Self {
        Self {
            data,
            plan: Vec::new(),
            plan_idx: 0,
            state: seed | 1,
            max_chunk: max_chunk.max(1),
            interrupt,
            reads: 0,
        }
    }

    fn planned(data: &'a [u8], plan: Vec<usize>) -> Self {
        Self {
            data,
            plan,
            plan_idx: 0,
            state: 1,
            max_chunk: 64,
            interrupt: false,
            reads: 0,
        }
    }

    fn next_want(&mut self) -> usize {
        if self.plan_idx < self.plan.len() {
            let n = self.plan[self.plan_idx];
            self.plan_idx += 1;
            return n.max(1);
        }
        self.state ^= self.state << 13;
        self.state ^= self.state >> 7;
        self.state ^= self.state << 17;
        1 + (self.state % self.max_chunk as u64) as usize
    }
}

impl Read for Chunked<'_> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        self.reads += 1;
        // Inject a retryable interruption on some reads, without moving data.
        if self.interrupt && self.reads % 7 == 0 {
            return Err(io::Error::new(
                io::ErrorKind::Interrupted,
                "simulated EINTR",
            ));
        }
        if self.data.is_empty() {
            return Ok(0);
        }
        let want = self.next_want();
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

fn apply_config(config: &mut Config, cfg: &ConfigKind) {
    config.expand_empty_elements = cfg.expand;
    config.trim_text_start = cfg.trim;
    config.trim_text_end = cfg.trim;
    config.allow_dangling_amp = cfg.dangling;
    config.check_end_names = cfg.check_end_names;
    config.check_comments = cfg.check_comments;
}

#[derive(Clone, Copy)]
struct ConfigKind {
    name: &'static str,
    expand: bool,
    trim: bool,
    dangling: bool,
    check_end_names: bool,
    check_comments: bool,
}

const CONFIGS: &[ConfigKind] = &[
    ConfigKind {
        name: "default",
        expand: false,
        trim: false,
        dangling: false,
        check_end_names: true,
        check_comments: false,
    },
    ConfigKind {
        name: "expand",
        expand: true,
        trim: false,
        dangling: false,
        check_end_names: true,
        check_comments: false,
    },
    ConfigKind {
        name: "trim",
        expand: false,
        trim: true,
        dangling: false,
        check_end_names: true,
        check_comments: false,
    },
    ConfigKind {
        name: "dangling",
        expand: false,
        trim: false,
        dangling: true,
        check_end_names: true,
        check_comments: false,
    },
    ConfigKind {
        name: "expand+trim",
        expand: true,
        trim: true,
        dangling: false,
        check_end_names: true,
        check_comments: false,
    },
    ConfigKind {
        name: "expand+dangling",
        expand: true,
        trim: false,
        dangling: true,
        check_end_names: true,
        check_comments: false,
    },
    ConfigKind {
        name: "trim+dangling",
        expand: false,
        trim: true,
        dangling: true,
        check_end_names: true,
        check_comments: false,
    },
    ConfigKind {
        name: "all",
        expand: true,
        trim: true,
        dangling: true,
        check_end_names: true,
        check_comments: true,
    },
    ConfigKind {
        name: "no-end-check",
        expand: true,
        trim: false,
        dangling: true,
        check_end_names: false,
        check_comments: false,
    },
    ConfigKind {
        name: "check-comments",
        expand: false,
        trim: false,
        dangling: false,
        check_end_names: true,
        check_comments: true,
    },
];

fn reference(xml: &str, cfg: &ConfigKind) -> Vec<String> {
    let mut reader = Reader::from_str(xml);
    apply_config(reader.config_mut(), cfg);
    let mut out = Vec::new();
    loop {
        match reader.read_event() {
            Ok(Event::Eof) => {
                out.push("Eof".to_string());
                break;
            }
            Ok(e) => out.push(format!("{} @{}", describe(&e), reader.buffer_position())),
            Err(e) => {
                out.push(format!("Err({}) @{}", e, reader.error_position()));
                if !matches!(e, quick_xml::Error::IllFormed(_)) {
                    break;
                }
            }
        }
    }
    out
}

fn streamed(cfg: &ConfigKind, source: Chunked<'_>) -> Vec<String> {
    let mut reader = Reader::from_reader(BufReader::with_capacity(4 * 1024, source));
    apply_config(reader.config_mut(), cfg);
    let mut out = Vec::new();
    let mut buf = Vec::new();
    loop {
        let result = reader.read_event_into(&mut buf);
        match result {
            Ok(Event::Eof) => {
                out.push("Eof".to_string());
                break;
            }
            Ok(e) => out.push(format!("{} @{}", describe(&e), reader.buffer_position())),
            Err(e) => {
                out.push(format!("Err({}) @{}", e, reader.error_position()));
                if !matches!(e, quick_xml::Error::IllFormed(_)) {
                    break;
                }
            }
        }
        buf.clear();
    }
    out
}

/// Runs one comparison and panics with full diagnostics on mismatch.
fn check(xml: &str, cfg: &ConfigKind, label: &str, source: Chunked<'_>) {
    let expected = reference(xml, cfg);
    let got = streamed(cfg, source);
    if got != expected {
        let i = got
            .iter()
            .zip(&expected)
            .take_while(|(a, b)| a == b)
            .count();
        let g = got.get(i).cloned().unwrap_or_else(|| "<missing>".into());
        let e = expected
            .get(i)
            .cloned()
            .unwrap_or_else(|| "<missing>".into());
        panic!(
            "MISMATCH\n  input: {:?}\n  config: {}\n  strategy: {}\n  event #{i}\n    expected {e}\n    got      {g}\n  full expected: {expected:#?}\n  full got:      {got:#?}",
            xml, cfg.name, label
        );
    }
}

fn run_strategies(xml: &str, cfg: &ConfigKind, failures: &mut usize) {
    let bytes = xml.as_bytes();
    // Every fixed block size from 1 up to 48 (covers byte-by-byte and all
    // small alignments), plus a few larger ones.
    let max_fixed = bytes.len().min(48).max(1);
    for n in 1..=max_fixed {
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            check(xml, cfg, &format!("fixed-{n}"), Chunked::fixed(bytes, n));
        }));
        if r.is_err() {
            *failures += 1;
            return;
        }
    }
    for n in [64, 100, 256, 1024, bytes.len()] {
        if n == 0 {
            continue;
        }
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            check(xml, cfg, &format!("fixed-{n}"), Chunked::fixed(bytes, n));
        }));
        if r.is_err() {
            *failures += 1;
            return;
        }
    }
    // Random 1..=64 arrivals with many seeds.
    for seed in 1..=24u64 {
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            check(
                xml,
                cfg,
                &format!("rand64-seed{seed}"),
                Chunked::random(bytes, seed * 7 + 1, 64, false),
            );
        }));
        if r.is_err() {
            *failures += 1;
            return;
        }
    }
    // Random smaller blocks too.
    for (max, seed) in [(1usize, 11u64), (2, 22), (3, 33), (7, 44), (16, 55)] {
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            check(
                xml,
                cfg,
                &format!("rand{max}-seed{seed}"),
                Chunked::random(bytes, seed, max, false),
            );
        }));
        if r.is_err() {
            *failures += 1;
            return;
        }
    }
    // Random arrivals with simulated EINTR.
    for seed in 1..=12u64 {
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            check(
                xml,
                cfg,
                &format!("eintr-seed{seed}"),
                Chunked::random(bytes, seed * 13 + 3, 64, true),
            );
        }));
        if r.is_err() {
            *failures += 1;
            return;
        }
    }
    // Explicit weird cut plans around every interesting boundary.
    let mut plan = Vec::new();
    for cut in 0..=bytes.len().min(200) {
        // two chunks: before/after `cut`, with a couple of extra tiny pieces
        plan.push(cut.max(1));
        plan.push(1);
        plan.push(bytes.len().saturating_sub(cut + 1).max(1));
        if !plan.is_empty() {
            let p = std::mem::take(&mut plan);
            let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                check(
                    xml,
                    cfg,
                    &format!("plan-cut{cut}"),
                    Chunked::planned(bytes, p),
                );
            }));
            if r.is_err() {
                *failures += 1;
                return;
            }
        }
    }
}

fn main() {
    let mut corpus: Vec<String> = Vec::new();

    // The two real documents.
    for path in ["examples/data/report.xsl", "examples/data/updates.atom"] {
        corpus.push(std::fs::read_to_string(path).expect("read data file"));
    }

    // Hand-crafted edge cases.
    corpus.extend([
        r#"<root/>"#.to_string(),
        r#"<root />"#.to_string(),
        r#"<a b="1"/>"#.to_string(),
        r#"<a b='1'/>"#.to_string(),
        r#"<a t="count(item) > 3">x</a>"#.to_string(),
        r#"<a label="latency > 120ms">y</a>"#.to_string(),
        r#"<a t='x > y' z="a > b">text</a>"#.to_string(),
        r#"<a b="/>" c='/>'/>"#.to_string(),
        r#"<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">"#
            .to_string(),
        r#"<title type="html">&#x5BA1; 审表订计知 &#8364; region alpha &#x901A;</title>"#
            .to_string(),
        r#"text with &amp; entity and &#x41; char ref and &#65; dec"#.to_string(),
        r#"dangling amp: a & b and & alone"#.to_string(),
        r#"broken ref: &amp without semicolon and &bad; and &#xZZ; and &#;"#.to_string(),
        r#"unclosed double quote <a t="abc>def"#.to_string(),
        r#"unclosed single quote <a t='abc>def"#.to_string(),
        r#"unclosed tag <a b="1" c="2"#.to_string(),
        r#"<a></b>"#.to_string(),
        r#"<a><b></a></b>"#.to_string(),
        r#"</orphan>"#.to_string(),
        r#"<a><a></a></a>"#.to_string(),
        r#"<!-- a comment with > inside -->"#.to_string(),
        r#"<!--split---><!----><!--x--->"#.to_string(),
        r#"<!-- bad -- comment -->"#.to_string(),
        r#"<![CDATA[abc]]>"#.to_string(),
        r#"<![CDATA[ a ]]> tail"#.to_string(),
        r#"<![CDATA[end split ]]>"#.to_string(),
        r#"<?pi data with > and ?> inside?>"#.to_string(),
        r#"<?xml version="1.0" encoding="UTF-8"?>"#.to_string(),
        r#"<?x?>"#.to_string(),
        r#"<!DOCTYPE root [<!ELEMENT root ANY>]><root/>"#.to_string(),
        r#"<!DOCTYPE html><html><head><title>t</title></head></html>"#.to_string(),
        r#"<a>   whitespace   </a>"#.to_string(),
        r#"<a>\n\t  \n</a>"#.to_string(),
        r#"<a attr="" attr2=''></a>"#.to_string(),
        r#"<a:b xmlns:a="urn:x"><a:c/></a:b>"#.to_string(),
        "".to_string(),
        "   ".to_string(),
        "<".to_string(),
        "</".to_string(),
        "<?".to_string(),
        "<!".to_string(),
        "<a".to_string(),
        "<a ".to_string(),
        "<a x".to_string(),
        "<a x=".to_string(),
        "<a x=\"".to_string(),
        "<a x=\"y".to_string(),
        "<a x=\"y\"".to_string(),
        "<a x=\"y\" ".to_string(),
        "<a x=\"y\" /".to_string(),
        "<a x=\"y\" / >".to_string(),
        "a&".to_string(),
        "a&#".to_string(),
        "a&#x".to_string(),
        "a&#x4".to_string(),
        "a&#x41".to_string(),
        "a&#x41;".to_string(),
        "a&am".to_string(),
        "a&amp".to_string(),
        "a&amp;".to_string(),
        "<a>&amp;&#x41;&lt;</a>".to_string(),
        "<a>multibyte: 日本語テスト € 🎉</a>".to_string(),
        "<root>\n  <child attr=\"v > w\">text &amp; more</child>\n</root>".to_string(),
    ]);

    let mut failures = 0usize;
    let mut checks = 0usize;
    for xml in &corpus {
        for cfg in CONFIGS {
            let before = failures;
            run_strategies(xml, cfg, &mut failures);
            if failures > before {
                // The panic message was printed by catch_unwind? No — the panic
                // payload is swallowed; re-print a marker and stop this input.
                eprintln!("FAILED on {:?} with config {}", truncate(xml), cfg.name);
                return_code(1);
            }
            checks += 1;
        }
    }
    println!("chunk_diff: all {checks} (document x config) groups passed");
}

fn truncate(s: &str) -> String {
    let t: String = s.chars().take(60).collect();
    format!("{t:?}...(len={})", s.len())
}

fn return_code(code: i32) -> ! {
    std::process::exit(code);
}
