//! Regression tests for the streaming `PcapNGReader` robustness fixes:
//!
//! - opening must succeed even when the first reads return a handful of bytes;
//! - every chunking plan (1 byte, 7 bytes, random, Unix socket) must yield the
//!   exact same raw block sequence as a whole-buffer parse, including
//!   multi-section files that switch endianness;
//! - no spurious `BufferTooSmall` / `UnexpectedEof` for blocks that fit the
//!   configured capacity;
//! - a block genuinely larger than the buffer still yields `BufferTooSmall`.

use pcap_parser::traits::PcapReaderIterator;
use pcap_parser::{
    parse_block_be, parse_block_le, Block, PcapError, PcapNGReader, BOM_MAGIC, SHB_MAGIC,
};
use std::io::Read;

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn below(&mut self, n: u64) -> usize {
        (self.next() % n) as usize
    }
}

fn put32(v: &mut Vec<u8>, x: u32, be: bool) {
    v.extend_from_slice(&if be { x.to_be_bytes() } else { x.to_le_bytes() });
}
fn put16(v: &mut Vec<u8>, x: u16, be: bool) {
    v.extend_from_slice(&if be { x.to_be_bytes() } else { x.to_le_bytes() });
}
fn pad4(v: &mut Vec<u8>) {
    while v.len() % 4 != 0 {
        v.push(0);
    }
}
fn end_opts(body: &mut Vec<u8>, be: bool) {
    put16(body, 0, be);
    put16(body, 0, be);
}
fn block(out: &mut Vec<u8>, ty: u32, body: &[u8], be: bool) {
    let len = 12 + body.len() as u32;
    put32(out, ty, be);
    put32(out, len, be);
    out.extend_from_slice(body);
    put32(out, len, be);
}

/// Multi-section capture with alternating byte order, small packets and a mix
/// of block types. Every block stays well under 256 bytes.
fn generate(seed: u64) -> Vec<u8> {
    let mut r = Rng(seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1);
    let mut out = Vec::new();
    let mut be = false;
    for _section in 0..6 {
        let mut b = Vec::new();
        put32(&mut b, BOM_MAGIC, be);
        put16(&mut b, 1, be);
        put16(&mut b, 0, be);
        b.extend_from_slice(&(-1i64).to_le_bytes());
        if r.below(2) == 0 {
            put16(&mut b, 3, be);
            put16(&mut b, 8, be);
            b.extend_from_slice(b"streamck");
            pad4(&mut b);
        }
        end_opts(&mut b, be);
        block(&mut out, SHB_MAGIC, &b, be);

        for i in 0..(1 + r.below(3)) {
            let mut b = Vec::new();
            put16(&mut b, [1u16, 101, 113][i % 3], be);
            put16(&mut b, 0, be);
            put32(&mut b, 65535, be);
            end_opts(&mut b, be);
            block(&mut out, pcap_parser::IDB_MAGIC, &b, be);
        }

        for _ in 0..60 {
            let caplen = 30 + r.below(90);
            let payload: Vec<u8> = (0..caplen).map(|_| r.next() as u8).collect();
            let mut b = Vec::new();
            match r.below(10) {
                0..=7 => {
                    put32(&mut b, 0, be);
                    put32(&mut b, r.next() as u32, be);
                    put32(&mut b, r.next() as u32, be);
                    put32(&mut b, caplen as u32, be);
                    put32(&mut b, caplen as u32, be);
                    b.extend_from_slice(&payload);
                    pad4(&mut b);
                    block(&mut out, pcap_parser::EPB_MAGIC, &b, be);
                }
                8 => {
                    put32(&mut b, caplen as u32, be);
                    b.extend_from_slice(&payload);
                    pad4(&mut b);
                    block(&mut out, pcap_parser::SPB_MAGIC, &b, be);
                }
                _ => {
                    put32(&mut b, 0, be);
                    put32(&mut b, 1, be);
                    put32(&mut b, 2, be);
                    let mut v = Vec::new();
                    put32(&mut v, r.next() as u32, be);
                    put32(&mut v, 0, be);
                    put16(&mut b, 4, be);
                    put16(&mut b, 8, be);
                    b.extend_from_slice(&v);
                    end_opts(&mut b, be);
                    block(&mut out, pcap_parser::ISB_MAGIC, &b, be);
                }
            }
        }
        be = !be;
    }
    out
}

#[derive(Clone, Copy, Debug)]
enum Plan {
    Whole,
    Fixed(usize),
    Rand(u64, usize),
}

struct ChunkReader<'a> {
    data: &'a [u8],
    plan: Plan,
    rng: Rng,
}

impl<'a> ChunkReader<'a> {
    fn new(data: &'a [u8], plan: Plan) -> Self {
        let seed = match plan {
            Plan::Rand(s, _) => s,
            _ => 1,
        };
        ChunkReader { data, plan, rng: Rng(seed.wrapping_mul(0x2545_F491_4F6C_DD1D) | 1) }
    }
}

impl Read for ChunkReader<'_> {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        let plan = self.plan;
        let max = match plan {
            Plan::Whole => buf.len(),
            Plan::Fixed(n) => n,
            Plan::Rand(_, m) => 1 + self.rng.below(m as u64),
        };
        let n = max.min(buf.len()).min(self.data.len());
        buf[..n].copy_from_slice(&self.data[..n]);
        self.data = &self.data[n..];
        Ok(n)
    }
}

/// Whole-buffer reference: raw wire bytes of every block, with endianness
/// tracked across sections exactly like the streaming reader does.
fn reference_raw(data: &[u8]) -> Vec<Vec<u8>> {
    let mut out = Vec::new();
    let mut rem = data;
    let mut be = false;
    while !rem.is_empty() {
        let res = if be { parse_block_be(rem) } else { parse_block_le(rem) };
        let (r, b) = res.expect("whole-buffer parse must succeed");
        let used = rem.len() - r.len();
        if let Block::SectionHeader(ref shb) = b {
            be = shb.big_endian();
        }
        out.push(rem[..used].to_vec());
        rem = r;
    }
    out
}

fn drain_reader<R: Read>(mut reader: PcapNGReader<R>) -> Result<Vec<Vec<u8>>, String> {
    let mut blocks = Vec::new();
    let mut idle = 0;
    loop {
        match reader.next() {
            Ok((offset, block)) => {
                idle = 0;
                drop(block);
                let raw = reader.data()[..offset].to_vec();
                blocks.push(raw);
                reader.consume(offset);
            }
            Err(PcapError::Eof) => break,
            Err(PcapError::Incomplete(_)) => {
                idle += 1;
                assert!(idle < 1_000_000, "no progress: too many refills");
                reader.refill().map_err(|e| format!("refill: {e:?}"))?;
            }
            Err(e) => return Err(format!("next: {e:?}")),
        }
    }
    Ok(blocks)
}

fn drain_boxed<'a>(reader: Box<dyn PcapReaderIterator + 'a>) -> Result<Vec<Vec<u8>>, String> {
    let mut reader = reader;
    let mut blocks = Vec::new();
    let mut idle = 0;
    loop {
        match reader.next() {
            Ok((offset, block)) => {
                idle = 0;
                drop(block);
                let raw = reader.data()[..offset].to_vec();
                blocks.push(raw);
                reader.consume(offset);
            }
            Err(PcapError::Eof) => break,
            Err(PcapError::Incomplete(_)) => {
                idle += 1;
                assert!(idle < 1_000_000);
                reader.refill().map_err(|e| format!("refill: {e:?}"))?;
            }
            Err(e) => return Err(format!("next: {e:?}")),
        }
    }
    Ok(blocks)
}

#[test]
fn chunked_reads_match_whole_parse_for_all_plans_and_capacities() {
    let data = generate(0xB016_06);
    let expected = reference_raw(&data);
    assert!(expected.len() > 300, "test capture should have many blocks");

    let plans = [
        Plan::Whole,
        Plan::Fixed(1),
        Plan::Fixed(7),
        Plan::Fixed(8),
        Plan::Fixed(13),
        Plan::Rand(1, 1),
        Plan::Rand(2, 64),
        Plan::Rand(3, 4096),
    ];
    let capacities = [256usize, 1024, 65536];
    for cap in capacities {
        for &plan in &plans {
            let reader = PcapNGReader::new(cap, ChunkReader::new(&data, plan))
                .expect("open must succeed for any read granularity");
            let got = drain_reader(reader)
                .map_err(|e| panic!("drain failed cap={cap} plan={}: {e}", plan.tag()))
                .unwrap();
            assert_eq!(
                got.len(),
                expected.len(),
                "block count mismatch cap={cap} plan={}",
                plan.tag()
            );
            assert_eq!(
                got, expected,
                "raw block sequence mismatch cap={cap} plan={}",
                plan.tag()
            );
        }
    }
}

#[test]
fn create_reader_opens_chunked_pcapng_and_matches() {
    let data = generate(0x5EED);
    let expected = reference_raw(&data);
    for plan in [Plan::Fixed(1), Plan::Fixed(7), Plan::Rand(7, 37)] {
        let reader = pcap_parser::create_reader(4096, ChunkReader::new(&data, plan))
            .expect("create_reader must open chunked pcapng");
        let got = drain_boxed(reader).expect("drain");
        assert_eq!(got.len(), expected.len(), "count for {}", plan.tag());
        assert_eq!(got, expected, "raw mismatch for {}", plan.tag());
    }
}

#[cfg(unix)]
#[test]
fn unix_socket_delivery_matches_whole_parse() {
    use std::os::unix::net::UnixStream;
    use std::io::Write;

    let data = generate(0x50C2);
    let expected = reference_raw(&data);
    let (tx, rx) = UnixStream::pair().unwrap();
    let owned = data.clone();
    let writer = std::thread::spawn(move || {
        let mut tx = tx;
        for chunk in owned.chunks(4096) {
            if tx.write_all(chunk).is_err() {
                break;
            }
        }
    });
    let reader = PcapNGReader::new(65536, rx).expect("socket reader open");
    let got = drain_reader(reader).expect("socket drain");
    writer.join().unwrap();
    assert_eq!(got.len(), expected.len());
    assert_eq!(got, expected);
}

#[test]
fn oversized_block_still_reports_buffer_too_small_with_chunked_input() {
    // Fixture: 9 parseable blocks, then a 1540-byte EPB with a 1024 buffer.
    let mut reader = pcap_parser::create_reader(1024, ChunkReader {
        data: include_bytes!("../assets/err-buffertoosmall.pcapng"),
        plan: Plan::Fixed(7),
        rng: Rng(1),
    })
    .expect("open");
    let mut blocks = 0;
    let mut refills = 0;
    loop {
        match reader.next() {
            Ok((offset, block)) => {
                drop(block);
                reader.consume(offset);
                blocks += 1;
            }
            Err(PcapError::Incomplete(_)) => {
                refills += 1;
                assert!(refills < 1_000_000, "refill loop stuck");
                reader.refill().unwrap();
            }
            Err(PcapError::BufferTooSmall) => break,
            Err(e) => panic!("unexpected error: {:?}", e),
        }
    }
    assert_eq!(blocks, 9);
}

impl Plan {
    fn tag(self) -> String {
        match self {
            Plan::Whole => "whole".to_string(),
            Plan::Fixed(n) => format!("fixed:{n}"),
            Plan::Rand(s, m) => format!("rand:{s}:{m}"),
        }
    }
}
