//! Read the same WARC data twice: once from memory, and once from a source that behaves like a
//! non-blocking pipe (data arrives in small pieces, sometimes "not ready yet", sometimes
//! interrupted by a signal). Both passes should report the same records.
//!
//! Usage: cargo run --example read_flaky [seed]

use std::io::{self, BufReader, Read};

use warc::{BufferedBody, Error, Record, RecordType, WarcHeader, WarcReader, WarcWriter};

struct FlakySource<'a> {
    data: &'a [u8],
    pos: usize,
    state: u64,
}

impl FlakySource<'_> {
    fn rand(&mut self) -> u64 {
        self.state ^= self.state << 13;
        self.state ^= self.state >> 7;
        self.state ^= self.state << 17;
        self.state
    }
}

impl Read for FlakySource<'_> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        match self.rand() % 10 {
            0 => return Err(io::Error::new(io::ErrorKind::WouldBlock, "not ready")),
            1 => return Err(io::Error::new(io::ErrorKind::Interrupted, "signal")),
            _ => {}
        }
        let want = 1 + (self.rand() % 64) as usize;
        let n = want.min(buf.len()).min(self.data.len() - self.pos);
        buf[..n].copy_from_slice(&self.data[self.pos..self.pos + n]);
        self.pos += n;
        Ok(n)
    }
}

fn sample_warc() -> Vec<u8> {
    let mut writer = WarcWriter::new(io::BufWriter::new(Vec::new()));
    for i in 0..40 {
        let body: Vec<u8> = (0..(i * 53) % 700)
            .map(|k| if k % 61 == 60 { b'\n' } else { b'a' + (k % 26) as u8 })
            .collect();
        let record = Record::<BufferedBody>::with_body(body)
            .tap_type(if i % 3 == 0 { RecordType::Response } else { RecordType::Resource });
        writer.write(&record).expect("write to memory");
    }
    writer.into_inner().expect("flush")
}

trait TapType {
    fn tap_type(self, t: RecordType) -> Self;
}

impl TapType for Record<BufferedBody> {
    fn tap_type(mut self, t: RecordType) -> Self {
        self.set_warc_type(t);
        self
    }
}

fn summarize<R: io::BufRead>(reader: R) -> (Vec<String>, usize) {
    let mut reader = WarcReader::new(reader);
    let mut stream = reader.stream_records();
    let mut out = Vec::new();
    let mut errors = 0;
    let mut calls = 0;
    while let Some(item) = stream.next_item() {
        calls += 1;
        if calls > 1000 {
            println!("  ... giving up after {} calls", calls);
            break;
        }
        match item {
            Err(Error::ReadData(ref e)) if e.kind() == io::ErrorKind::WouldBlock => continue,
            Err(e) => {
                errors += 1;
                if errors <= 3 {
                    println!("  error: {:?}", e);
                }
            }
            Ok(mut record) => {
                let id = record.header(WarcHeader::RecordID).unwrap_or_default().into_owned();
                let len = record.content_length();
                // read every other body, skip the rest
                if out.len() % 2 == 0 {
                    let mut body = Vec::new();
                    loop {
                        match record.read_to_end(&mut body) {
                            Ok(_) => break,
                            Err(e) if e.kind() == io::ErrorKind::WouldBlock => continue,
                            Err(e) => {
                                println!("  body error: {:?}", e);
                                break;
                            }
                        }
                    }
                    out.push(format!("{} len={} read={}", id, len, body.len()));
                } else {
                    out.push(format!("{} len={} skipped", id, len));
                }
            }
        }
    }
    (out, errors)
}

fn main() {
    let seed: u64 = std::env::args()
        .nth(1)
        .and_then(|s| s.parse().ok())
        .unwrap_or(1);
    let data = sample_warc();

    println!("in-memory read:");
    let (direct, direct_errors) = summarize(BufReader::new(&data[..]));
    println!("  {} records, {} errors", direct.len(), direct_errors);

    println!("flaky source (seed {}):", seed);
    let source = FlakySource { data: &data, pos: 0, state: seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1 };
    let (flaky, flaky_errors) = summarize(BufReader::new(source));
    println!("  {} records, {} errors", flaky.len(), flaky_errors);

    let same = direct == flaky && direct_errors == flaky_errors;
    println!("same result: {}", same);
    if !same {
        std::process::exit(1);
    }
}
