//! End-to-end tests for reading binary Ion 1.0 from an `io::Read` in arbitrarily small chunks.
//!
//! These mirror the ingestion pattern the library is used for: fixed-size, preallocated segments
//! whose unused tail is NOP padding, with local symbol tables (some appended mid-segment),
//! annotated records, and records that have been retracted in place by overwriting their bytes
//! with padding. The materialized values must be identical to reading the same bytes as one slice
//! at every read granularity, including one byte at a time, and the error reported for truncated
//! or corrupt data must match the whole-buffer read.

use ion_rs::{Element, IonError};
use std::io::{self, Read};

/// Hands out the wrapped bytes in fixed-size (or randomized 1..=max) chunks, like a socket whose
/// `read` returns however much data is currently available.
struct ChunkedRead {
    data: Vec<u8>,
    pos: usize,
    chunk: usize,
    fixed: bool,
    rng: u64,
}

impl ChunkedRead {
    fn fixed(data: Vec<u8>, chunk: usize) -> Self {
        Self {
            data,
            pos: 0,
            chunk,
            fixed: true,
            rng: 0,
        }
    }

    fn random(data: Vec<u8>, max_chunk: usize, seed: u64) -> Self {
        Self {
            data,
            pos: 0,
            chunk: max_chunk,
            fixed: false,
            rng: seed,
        }
    }
}

impl Read for ChunkedRead {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        if self.pos == self.data.len() {
            return Ok(0);
        }
        let mut n = self.chunk;
        if !self.fixed {
            self.rng ^= self.rng << 13;
            self.rng ^= self.rng >> 7;
            self.rng ^= self.rng << 17;
            n = 1 + (self.rng as usize % self.chunk);
        }
        let n = n.min(buf.len()).min(self.data.len() - self.pos);
        buf[..n].copy_from_slice(&self.data[self.pos..self.pos + n]);
        self.pos += n;
        Ok(n)
    }
}

// ---- A minimal hand-rolled binary Ion 1.0 encoder, sufficient to lay out segments. ----

fn var_uint(mut n: usize) -> Vec<u8> {
    let mut out = vec![(n & 0x7F) as u8 | 0x80];
    n >>= 7;
    while n > 0 {
        out.push((n & 0x7F) as u8);
        n >>= 7;
    }
    out.reverse();
    out
}

fn typed(type_code: u8, body: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(body.len() + 4);
    if body.len() < 14 {
        out.push(type_code << 4 | body.len() as u8);
    } else {
        out.push(type_code << 4 | 14);
        out.extend(var_uint(body.len()));
    }
    out.extend_from_slice(body);
    out
}

fn string(s: &str) -> Vec<u8> {
    typed(8, s.as_bytes())
}

fn symbol(sid: usize) -> Vec<u8> {
    // A symbol value's body is a plain big-endian minimal UInt (not a VarUInt: no end bit).
    let be = (sid as u64).to_be_bytes();
    let skip = be.iter().take_while(|b| **b == 0).count();
    typed(7, &be[skip..])
}

fn list(items: &[Vec<u8>]) -> Vec<u8> {
    typed(11, &items.concat())
}

fn structure(fields: &[(usize, Vec<u8>)]) -> Vec<u8> {
    let mut body = vec![];
    for (sid, value) in fields {
        body.extend(var_uint(*sid));
        body.extend_from_slice(value);
    }
    typed(13, &body)
}

fn annotated(sids: &[usize], value: Vec<u8>) -> Vec<u8> {
    let sequence: Vec<u8> = sids.iter().flat_map(|sid| var_uint(*sid)).collect();
    let mut body = var_uint(sequence.len());
    body.extend(sequence);
    body.extend(value);
    typed(14, &body)
}

fn nop_pad(total: usize) -> Vec<u8> {
    if total <= 14 {
        let mut out = vec![(total - 1) as u8];
        out.resize(total, 0);
        return out;
    }
    for header in 2..8 {
        let body = total - header;
        if body >= 14 && var_uint(body).len() == header - 1 {
            let mut out = vec![0x0E];
            out.extend(var_uint(body));
            out.resize(total, 0);
            return out;
        }
    }
    let mut out = vec![0x00];
    out.extend(nop_pad(total - 1));
    out
}

const IVM: [u8; 4] = [0xE0, 0x01, 0x00, 0xEA];
const NAMES: [&str; 8] = [
    "id", "name", "tags", "payload", "event", "snapshot", "v2", "shard",
];

fn symbol_table(symbols: &[String], append: bool) -> Vec<u8> {
    let mut fields = vec![];
    if append {
        fields.push((6, symbol(3))); // imports: $ion_symbol_table
    }
    fields.push((
        7,
        list(&symbols.iter().map(|s| string(s)).collect::<Vec<_>>()),
    ));
    annotated(&[3], structure(&fields))
}

/// Builds three segments, each with an IVM, a local symbol table, annotated application records,
/// a mid-segment appended symbol table, retracted (padded) records, and a padded tail.
fn journal() -> Vec<u8> {
    let segment: usize = 96 * 1024;
    let mut out = vec![];
    for seg in 0..3u8 {
        let start = out.len();
        out.extend(IVM);
        out.extend(symbol_table(&NAMES.map(String::from), false));
        // The initial table defines SIDs 10..=17; the first appended symbol gets SID 18. Each
        // segment begins with a fresh (non-append) table, so the counter resets with the segment.
        let mut next_sid = 18usize;
        let mut record = 0usize;
        while out.len() - start < segment / 3 {
            let kind = record % 11;
            if kind == 0 {
                // A retracted record: its bytes were overwritten in place with padding.
                out.extend(nop_pad(1 + (record * 37) % 300));
            } else if kind == 1 {
                let syms: Vec<String> = (0..4)
                    .map(|i| format!("shard-{seg}-{next_sid}-{i}"))
                    .collect();
                next_sid += syms.len();
                out.extend(symbol_table(&syms, true));
            } else if kind == 2 {
                let body: Vec<u8> = (0..(512 + record * 137 % 512))
                    .map(|i| (i * 31 % 251) as u8)
                    .collect();
                let blob = typed(10, &body);
                let rec = annotated(
                    &[15, 16],
                    structure(&[
                        (10, typed(2, &(record as u64).to_be_bytes()[..])),
                        (13, blob),
                    ]),
                );
                out.extend(rec);
            } else {
                let tag = if next_sid > 18 {
                    18 + (record * 7) % (next_sid - 18)
                } else {
                    17
                };
                let rec = annotated(
                    &[14],
                    structure(&[
                        (10, typed(2, &(record as u64).to_be_bytes()[..])),
                        (11, string(&format!("rec-{record}"))),
                        (
                            12,
                            list(&[symbol(tag), typed(2, &(record as i64).to_be_bytes()[..])]),
                        ),
                    ]),
                );
                out.extend(rec);
            }
            record += 1;
        }
        let used = out.len() - start;
        out.extend(nop_pad(segment - used));
    }
    out
}

fn read_all(input: Box<dyn Read>) -> (Vec<String>, Option<String>) {
    let mut values = vec![];
    let iter = match Element::iter(input) {
        Ok(iter) => iter,
        Err(e) => return (values, Some(error_key(&e))),
    };
    for item in iter {
        match item {
            Ok(element) => values.push(element.to_string()),
            Err(e) => return (values, Some(error_key(&e))),
        }
    }
    (values, None)
}

/// A stable comparison key: error variant plus its display text, so messages are compared too.
fn error_key(error: &IonError) -> String {
    let variant = match error {
        IonError::Io(_) => "Io",
        IonError::Incomplete(_) => "Incomplete",
        IonError::Decoding(_) => "Decoding",
        IonError::Encoding(_) => "Encoding",
        IonError::IllegalOperation(_) => "IllegalOperation",
        IonError::Conversion(_) => "Conversion",
        IonError::Application(_) => "Application",
        _ => "other",
    };
    format!("{variant}: {error}")
}

fn whole_buffer(data: &[u8]) -> (Vec<String>, Option<String>) {
    let mut values = vec![];
    let iter = Element::iter(data).expect("whole-buffer iter construction");
    for item in iter {
        match item {
            Ok(element) => values.push(element.to_string()),
            Err(e) => return (values, Some(error_key(&e))),
        }
    }
    (values, None)
}

#[test]
fn every_read_granularity_matches_the_whole_buffer_read() {
    let data = journal();
    let (reference, reference_err) = whole_buffer(&data);
    assert!(
        reference.len() > 100,
        "the journal should contain many records, got {} values and error {:?}; total bytes {}",
        reference.len(),
        reference_err,
        data.len()
    );
    assert!(reference_err.is_none());

    // Every fixed granularity from one byte up to a few KiB, plus randomized small reads.
    for chunk in (1..=64).chain([128, 257, 1024, 4096, 8192]) {
        let (values, err) = read_all(Box::new(ChunkedRead::fixed(data.clone(), chunk)));
        assert_eq!(err, reference_err, "chunk size {chunk}");
        assert_eq!(values, reference, "chunk size {chunk}");
    }
    for seed in 0..8u64 {
        let (values, err) = read_all(Box::new(ChunkedRead::random(
            data.clone(),
            512,
            0x9E37 ^ seed,
        )));
        assert_eq!(err, reference_err, "random seed {seed}");
        assert_eq!(values, reference, "random seed {seed}");
    }
}

#[test]
fn truncation_at_every_byte_has_matching_error_kind_and_values() {
    let data = journal();
    // Sampling every cut keeps the test fast while still exercising boundaries inside headers,
    // annotation wrappers, symbol tables, NOP pads (including the multi-MiB-style long pads), and
    // value bodies.
    let step = (data.len() / 400).max(1);
    let mut cut = 4usize; // an IVM prefix alone is a valid input
    while cut <= data.len() {
        let prefix = &data[..cut];
        let (whole_values, whole_err) = whole_buffer(prefix);
        let (stream_values, stream_err) =
            read_all(Box::new(ChunkedRead::fixed(prefix.to_vec(), 1)));
        assert_eq!(
            stream_values, whole_values,
            "value sequence differs at cut {cut}"
        );
        assert_eq!(stream_err, whole_err, "error differs at cut {cut}");
        cut += step;
    }
}

#[test]
fn large_pad_interior_is_skipped_without_buffering_it() {
    // A small record, then a NOP pad whose (multi-byte) length is far larger than anything a
    // read() call returns, then another record. The records must both surface and no error occurs.
    let pad_len: usize = 256 * 1024;
    let mut data = IVM.to_vec();
    data.extend(string("before"));
    data.extend(nop_pad(pad_len));
    data.extend(string("after"));

    for chunk in 1..=9 {
        let (values, err) = read_all(Box::new(ChunkedRead::fixed(data.clone(), chunk)));
        assert_eq!(err, None, "chunk {chunk}");
        assert_eq!(values, vec!["\"before\"", "\"after\""], "chunk {chunk}");
    }

    // Cutting the stream inside the pad's body must report the same incomplete-NOP error as a
    // whole-buffer read, after yielding the record that precedes it.
    let pad = nop_pad(pad_len);
    let header_size = pad.iter().take_while(|b| **b & 0x80 == 0).count() + 1;
    let pad_start = 4 + string("before").len();
    let truncated_len = pad_start + header_size + 5;
    let truncated = &data[..truncated_len];
    let (whole_values, whole_err) = whole_buffer(truncated);
    let (stream_values, stream_err) = read_all(Box::new(ChunkedRead::fixed(truncated.to_vec(), 1)));
    assert_eq!(stream_values, whole_values);
    assert_eq!(stream_err, whole_err);
    assert_eq!(whole_values, vec!["\"before\""]);
    assert!(whole_err.unwrap().starts_with("Incomplete:"));
}

#[test]
fn corrupt_data_reports_the_same_error_as_the_whole_buffer_read() {
    // A complete string, NOP padding, then a string whose body contains invalid UTF-8.
    let mut data = IVM.to_vec();
    data.extend(string("ok"));
    data.extend(nop_pad(37));
    data.push(0x82); // string descriptor, declared length 2
    data.extend_from_slice(&[0xFF, 0xFE]);
    data.extend(string("never reached"));

    let (whole_values, whole_err) = whole_buffer(&data);
    for chunk in [1usize, 2, 7, 61, 4096] {
        let (values, err) = read_all(Box::new(ChunkedRead::fixed(data.clone(), chunk)));
        assert_eq!(values, whole_values, "chunk {chunk}");
        assert_eq!(err, whole_err, "chunk {chunk}");
    }
    assert_eq!(whole_values, vec!["\"ok\""]);
    assert_eq!(
        whole_err,
        Some("Decoding: found a string with invalid utf-8 data".to_string())
    );
}
