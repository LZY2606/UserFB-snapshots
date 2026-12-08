//! tokdump: run the html5ever tokenizer over a document while feeding it in
//! chunks, and print a normalized token stream.
//!
//! Adjacent character tokens are merged into one `T "..."` line, so the output
//! does not depend on how the tokenizer happened to split text runs.  Parse
//! errors are collected and listed after the tokens.  The last line is a
//! digest over everything printed before it, so two runs can be compared with
//! `--quiet` without keeping the full dump.
//!
//! Usage:
//!   tokdump [--chunks SPEC] [--quiet] [--stats] FILE
//!   tokdump [--chunks SPEC] [--quiet] [--stats] --synth KIND MIB
//!
//! SPEC is `whole`, a fixed size in bytes (`1`, `4096`), or `rand:SEED:MAX`
//! for pseudo-random chunk sizes in 1..=MAX.  Chunks never split a UTF-8
//! sequence.

use std::cell::{Cell, RefCell};
use std::fs;
use std::io::{self, BufWriter, Write};
use std::process;
use std::time::Instant;

use html5ever::tendril::StrTendril;
use html5ever::tokenizer::states::RawKind;
use html5ever::tokenizer::{
    BufferQueue, CharacterTokens, CommentToken, DoctypeToken, EOFToken, EndTag,
    NullCharacterToken, ParseError, StartTag, TagToken, Token, TokenSink, TokenSinkResult,
    Tokenizer, TokenizerOpts,
};

// ---------------------------------------------------------------------------
// output

fn fnv(mut h: u64, s: &str) -> u64 {
    for b in s.bytes() {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    h
}

struct Out {
    quiet: bool,
    w: BufWriter<io::Stdout>,
    hash: u64,
}

impl Out {
    fn put(&mut self, s: &str) {
        self.hash = fnv(self.hash, s);
        if !self.quiet {
            self.w.write_all(s.as_bytes()).unwrap();
        }
    }
}

fn escape(s: &str, out: &mut String) {
    for c in s.chars() {
        match c {
            '\\' => out.push_str("\\\\"),
            '"' => out.push_str("\\\""),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 || c as u32 == 0x7f => {
                out.push_str(&format!("\\u{{{:x}}}", c as u32))
            },
            c => out.push(c),
        }
    }
}

struct Dump {
    out: RefCell<Out>,
    in_text: Cell<bool>,
    text_bytes: Cell<u64>,
    /// Error messages in order (only kept when printing them).
    errors: RefCell<Vec<String>>,
    error_count: Cell<u64>,
    error_hash: Cell<u64>,
}

impl Dump {
    fn close_text(&self) {
        if self.in_text.replace(false) {
            self.out.borrow_mut().put("\"\n");
        }
    }

    fn text(&self, s: &str) {
        let mut buf = String::with_capacity(s.len() + 8);
        if !self.in_text.replace(true) {
            buf.push_str("T \"");
        }
        escape(s, &mut buf);
        self.text_bytes.set(self.text_bytes.get() + s.len() as u64);
        self.out.borrow_mut().put(&buf);
    }

    fn line(&self, s: &str) {
        self.close_text();
        let mut o = self.out.borrow_mut();
        o.put(s);
        o.put("\n");
    }
}

impl TokenSink for Dump {
    type Handle = ();

    fn process_token(&self, token: Token, _line: u64) -> TokenSinkResult<()> {
        match token {
            CharacterTokens(t) => self.text(&t),
            NullCharacterToken => self.text("\0"),
            ParseError(e) => {
                self.error_count.set(self.error_count.get() + 1);
                self.error_hash.set(fnv(fnv(self.error_hash.get(), &e), "\n"));
                if !self.out.borrow().quiet {
                    self.errors.borrow_mut().push(e.into_owned());
                }
            },
            TagToken(tag) => {
                let mut s = String::new();
                s.push('<');
                if tag.kind == EndTag {
                    s.push('/');
                }
                s.push_str(&tag.name);
                for a in tag.attrs.iter() {
                    s.push(' ');
                    s.push_str(&a.name.local);
                    s.push_str("=\"");
                    escape(&a.value, &mut s);
                    s.push('"');
                }
                if tag.self_closing {
                    s.push('/');
                }
                s.push('>');
                self.line(&s);
                if tag.kind == StartTag {
                    return match &*tag.name {
                        "title" | "textarea" => TokenSinkResult::RawData(RawKind::Rcdata),
                        "style" | "xmp" | "iframe" | "noembed" | "noframes" => {
                            TokenSinkResult::RawData(RawKind::Rawtext)
                        },
                        "script" => TokenSinkResult::RawData(RawKind::ScriptData),
                        "plaintext" => TokenSinkResult::Plaintext,
                        _ => TokenSinkResult::Continue,
                    };
                }
            },
            CommentToken(c) => {
                let mut s = String::from("COMMENT \"");
                escape(&c, &mut s);
                s.push('"');
                self.line(&s);
            },
            DoctypeToken(d) => {
                let f = |o: &Option<StrTendril>| match o {
                    Some(t) => {
                        let mut s = String::from("\"");
                        escape(t, &mut s);
                        s.push('"');
                        s
                    },
                    None => "-".to_string(),
                };
                self.line(&format!(
                    "DOCTYPE {} {} {} quirks={}",
                    f(&d.name),
                    f(&d.public_id),
                    f(&d.system_id),
                    d.force_quirks
                ));
            },
            EOFToken => self.line("EOF"),
        }
        TokenSinkResult::Continue
    }
}

// ---------------------------------------------------------------------------
// chunking

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        // xorshift64*
        let mut x = self.0;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        self.0 = x;
        x.wrapping_mul(0x2545F4914F6CDD1D)
    }
}

enum Spec {
    Whole,
    Fixed(usize),
    Rand(Rng, usize),
}

impl Spec {
    fn parse(s: &str) -> Spec {
        if s == "whole" {
            return Spec::Whole;
        }
        if let Some(rest) = s.strip_prefix("rand:") {
            let mut it = rest.splitn(2, ':');
            let seed: u64 = it.next().and_then(|v| v.parse().ok()).unwrap_or_else(|| usage());
            let max: usize = it.next().and_then(|v| v.parse().ok()).unwrap_or_else(|| usage());
            if max == 0 {
                usage();
            }
            return Spec::Rand(Rng(seed.wrapping_mul(0x9E3779B97F4A7C15) | 1), max);
        }
        match s.parse::<usize>() {
            Ok(n) if n > 0 => Spec::Fixed(n),
            _ => usage(),
        }
    }

    fn next_len(&mut self) -> usize {
        match self {
            Spec::Whole => usize::MAX,
            Spec::Fixed(n) => *n,
            Spec::Rand(r, max) => 1 + (r.next() % *max as u64) as usize,
        }
    }
}

/// Cut `s` into chunks according to `spec`, never inside a UTF-8 sequence.
fn chunks<'a>(s: &'a str, spec: &mut Spec, mut f: impl FnMut(&'a str)) {
    let mut pos = 0;
    while pos < s.len() {
        let want = spec.next_len();
        let mut end = if want >= s.len() - pos { s.len() } else { pos + want };
        while !s.is_char_boundary(end) {
            end += 1;
        }
        f(&s[pos..end]);
        pos = end;
    }
}

// ---------------------------------------------------------------------------
// synthetic streams (generated piece by piece, never held in memory whole)

/// A long build log rendered as HTML, about `mib` MiB.  Most of it is
/// ordinary markup with character references; every artifact line carries a
/// 64-digit hex signature, and halfway through a crashed step dumps its core
/// as one hex run of `mib / 2` MiB.
fn synth_buildlog(mib: usize, mut emit: impl FnMut(&str)) {
    const HEX: &[u8] = b"0123456789abcdef";
    let mut rng = Rng(0x5eed_0b17_d106);
    emit("<!DOCTYPE html>\n<html><head><title>build #4471 &mdash; logs</title></head><body>\n");
    let target = mib << 20;
    let mut written = 0usize;
    let mut dumped = false;
    let mut line = 0u64;
    let mut piece = String::new();
    while written < target {
        piece.clear();
        line += 1;
        if !dumped && written >= target / 4 {
            dumped = true;
            emit("<pre class=\"core\">step 77 crashed, core=&");
            let mut left = (mib << 20) / 2;
            while left > 0 {
                piece.clear();
                for _ in 0..left.min(1 << 16) {
                    piece.push(HEX[(rng.next() >> 60) as usize] as char);
                }
                left -= piece.len();
                written += piece.len();
                emit(&piece);
            }
            emit(";</pre>\n");
            continue;
        }
        if line % 512 == 0 {
            piece.push_str("<p class=\"artifact\">sha=&");
            for _ in 0..64 {
                piece.push(HEX[(rng.next() >> 60) as usize] as char);
            }
            piece.push_str(";</p>\n");
        } else {
            let k = rng.next() % 6;
            let n = rng.next() % 100_000;
            match k {
                0 => piece.push_str(&format!(
                    "<p>step {line}: cc -O2 -c src/mod{n}.c &amp;&amp; ar rcs libx.a mod{n}.o</p>\n"
                )),
                1 => piece.push_str(&format!(
                    "<p class=\"warn\">warning: {n} &lt; limit &not; fatal &copy;vendor</p>\n"
                )),
                2 => piece.push_str(&format!(
                    "<a href=\"/job?id={n}&amp;step={line}&lang=en\">job {n}</a>\n"
                )),
                3 => piece.push_str(&format!("<p>elapsed {n}ms &plusmn; 3 &mdash; ok</p>\n")),
                4 => piece.push_str(&format!("<!-- shard {n} -->\n<p>&nbsp;&nbsp;{n}</p>\n")),
                _ => piece.push_str(&format!("<p>{n} &gt; {line} &notin; set &ampq;</p>\n")),
            }
        }
        written += piece.len();
        emit(&piece);
    }
    emit("</body></html>\n");
}

// ---------------------------------------------------------------------------

#[repr(C)]
struct RUsage([i64; 18]);

extern "C" {
    fn getrusage(who: i32, usage: *mut RUsage) -> i32;
}

fn peak_rss_mib() -> f64 {
    let mut ru = RUsage([0; 18]);
    unsafe {
        getrusage(0, &mut ru);
    }
    let v = ru.0[4] as f64;
    if cfg!(target_os = "macos") {
        v / (1024.0 * 1024.0)
    } else {
        v / 1024.0
    }
}

fn usage() -> ! {
    eprintln!("usage: tokdump [--chunks SPEC] [--quiet] [--stats] (FILE | --synth buildlog MIB)");
    process::exit(2);
}

fn main() {
    let mut spec = Spec::Whole;
    let mut quiet = false;
    let mut stats = false;
    let mut file: Option<String> = None;
    let mut synth: Option<(String, usize)> = None;
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--chunks" => spec = Spec::parse(&args.next().unwrap_or_else(|| usage())),
            "--quiet" => quiet = true,
            "--stats" => stats = true,
            "--synth" => {
                let kind = args.next().unwrap_or_else(|| usage());
                let mib = args.next().and_then(|v| v.parse().ok()).unwrap_or_else(|| usage());
                synth = Some((kind, mib));
            },
            _ if a.starts_with("--") => usage(),
            _ => file = Some(a),
        }
    }

    let sink = Dump {
        out: RefCell::new(Out {
            quiet,
            w: BufWriter::new(io::stdout()),
            hash: 0xcbf29ce484222325,
        }),
        in_text: Cell::new(false),
        text_bytes: Cell::new(0),
        errors: RefCell::new(Vec::new()),
        error_count: Cell::new(0),
        error_hash: Cell::new(0xcbf29ce484222325),
    };
    let tok = Tokenizer::new(sink, TokenizerOpts::default());
    let input = BufferQueue::default();
    let t0 = Instant::now();
    let mut fed = 0u64;

    let mut feed = |s: &str| {
        fed += s.len() as u64;
        input.push_back(StrTendril::from_slice(s));
        let _ = tok.feed(&input);
    };

    match (&file, &synth) {
        (Some(path), None) => {
            let bytes = fs::read(path).unwrap_or_else(|e| {
                eprintln!("tokdump: {path}: {e}");
                process::exit(1);
            });
            let text = String::from_utf8_lossy(&bytes).into_owned();
            chunks(&text, &mut spec, &mut feed);
        },
        (None, Some((kind, mib))) if kind == "buildlog" => {
            // Re-chunk the generated pieces according to SPEC.
            let mut pending = String::new();
            let mut want = spec.next_len();
            synth_buildlog(*mib, |piece| {
                pending.push_str(piece);
                while pending.len() >= want && want != usize::MAX {
                    let mut end = want;
                    while !pending.is_char_boundary(end) {
                        end += 1;
                    }
                    feed(&pending[..end]);
                    pending.drain(..end);
                    want = spec.next_len();
                }
                if want == usize::MAX && pending.len() >= 1 << 16 {
                    feed(&pending);
                    pending.clear();
                }
            });
            if !pending.is_empty() {
                feed(&pending);
            }
        },
        _ => usage(),
    }
    tok.end();

    let sink = &tok.sink;
    sink.close_text();
    let errors = sink.errors.borrow();
    {
        let mut o = sink.out.borrow_mut();
        if !o.quiet {
            o.w.write_all(format!("ERRORS {}\n", sink.error_count.get()).as_bytes()).unwrap();
            for e in errors.iter() {
                o.w.write_all(format!("E {e}\n").as_bytes()).unwrap();
            }
        }
        let line = format!(
            "DIGEST tokens={:016x} errors={:016x} bytes={} text={} nerr={}\n",
            o.hash,
            sink.error_hash.get(),
            fed,
            sink.text_bytes.get(),
            sink.error_count.get()
        );
        o.w.write_all(line.as_bytes()).unwrap();
        if stats {
            let l = format!(
                "RSS peak={:.1} MiB time={:.2}s\n",
                peak_rss_mib(),
                t0.elapsed().as_secs_f64()
            );
            o.w.write_all(l.as_bytes()).unwrap();
        }
        o.w.flush().unwrap();
    }
}
