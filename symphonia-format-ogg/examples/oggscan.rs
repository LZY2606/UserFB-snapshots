// Demux an Ogg file and print one line per packet, then I/O statistics.
//
// Usage: oggscan <file> [seek-ts ...]
//
// Each optional `seek-ts` is a timestamp (in the first track's time base). The file is first
// demuxed to the end, then each seek is performed and the next 8 packets after it are printed.

use std::env;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;

use symphonia_core::errors::Error;
use symphonia_core::formats::{FormatOptions, FormatReader, SeekMode, SeekTo};
use symphonia_core::io::{MediaSource, MediaSourceStream, MediaSourceStreamOptions};
use symphonia_core::units::Timestamp;
use symphonia_format_ogg::OggReader;

#[derive(Default)]
struct Stats {
    bytes: AtomicU64,
    reads: AtomicU64,
    seeks: AtomicU64,
}

struct CountingFile {
    file: File,
    len: u64,
    stats: Arc<Stats>,
}

impl Read for CountingFile {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        let n = self.file.read(buf)?;
        self.stats.bytes.fetch_add(n as u64, Ordering::Relaxed);
        self.stats.reads.fetch_add(1, Ordering::Relaxed);
        Ok(n)
    }
}

impl Seek for CountingFile {
    fn seek(&mut self, pos: SeekFrom) -> std::io::Result<u64> {
        self.stats.seeks.fetch_add(1, Ordering::Relaxed);
        self.file.seek(pos)
    }
}

impl MediaSource for CountingFile {
    fn is_seekable(&self) -> bool {
        true
    }

    fn byte_len(&self) -> Option<u64> {
        Some(self.len)
    }
}

fn fnv(data: &[u8]) -> u64 {
    let mut h: u64 = 0xcbf29ce484222325;
    for &b in data {
        h ^= u64::from(b);
        h = h.wrapping_mul(0x100000001b3);
    }
    h
}

fn err_class(e: &Error) -> String {
    match e {
        Error::IoError(io) => format!("io:{:?}", io.kind()),
        Error::DecodeError(_) => "decode".to_string(),
        Error::SeekError(k) => format!("seek:{:?}", k),
        Error::Unsupported(_) => "unsupported".to_string(),
        Error::LimitError(_) => "limit".to_string(),
        Error::ResetRequired => "reset".to_string(),
        _ => "other".to_string(),
    }
}

fn print_stats(tag: &str, stats: &Stats) {
    println!(
        "{tag} bytes_read={} reads={} seeks={}",
        stats.bytes.load(Ordering::Relaxed),
        stats.reads.load(Ordering::Relaxed),
        stats.seeks.load(Ordering::Relaxed)
    );
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.len() < 2 {
        eprintln!("usage: oggscan <file> [seek-ts ...]");
        std::process::exit(2);
    }

    let file = File::open(&args[1]).expect("open input");
    let len = file.metadata().expect("stat input").len();
    let stats = Arc::new(Stats::default());
    let src = CountingFile { file, len, stats: Arc::clone(&stats) };
    let mss = MediaSourceStream::new(Box::new(src), MediaSourceStreamOptions::default());

    let mut reader = match OggReader::try_new(mss, FormatOptions::default()) {
        Ok(r) => r,
        Err(e) => {
            println!("open-error {}", err_class(&e));
            print_stats("open", &stats);
            return;
        }
    };

    print_stats("open", &stats);
    for t in reader.tracks() {
        println!("track id={:#x} frames={:?}", t.id, t.num_frames);
    }

    let mut count = 0u64;
    loop {
        match reader.next_packet() {
            Ok(Some(p)) => {
                count += 1;
                println!(
                    "pkt track={:#x} pts={} dur={} len={} h={:016x}",
                    p.track_id,
                    p.pts.get(),
                    p.dur.get(),
                    p.data.len(),
                    fnv(&p.data)
                );
            }
            Ok(None) => {
                println!("end packets={count}");
                break;
            }
            Err(Error::ResetRequired) => {
                println!("reset");
                for t in reader.tracks() {
                    println!("track id={:#x} frames={:?}", t.id, t.num_frames);
                }
            }
            Err(e) => {
                println!("stop packets={count} {}", err_class(&e));
                break;
            }
        }
    }
    print_stats("demux", &stats);

    let track_id = reader.tracks().first().map(|t| t.id).unwrap_or(0);
    for arg in &args[2..] {
        let ts: i64 = arg.parse().expect("seek timestamp");
        let before = stats.bytes.load(Ordering::Relaxed);
        match reader.seek(SeekMode::Accurate, SeekTo::Timestamp { ts: Timestamp::from(ts), track_id }) {
            Ok(to) => {
                println!("seek {ts} -> actual={}", to.actual_ts.get());
                for _ in 0..8 {
                    match reader.next_packet() {
                        Ok(Some(p)) => println!(
                            "  pkt track={:#x} pts={} len={} h={:016x}",
                            p.track_id,
                            p.pts.get(),
                            p.data.len(),
                            fnv(&p.data)
                        ),
                        Ok(None) => break,
                        Err(e) => {
                            println!("  stop {}", err_class(&e));
                            break;
                        }
                    }
                }
            }
            Err(e) => println!("seek {ts} -> error {}", err_class(&e)),
        }
        println!("seek-bytes {}", stats.bytes.load(Ordering::Relaxed) - before);
    }
}
