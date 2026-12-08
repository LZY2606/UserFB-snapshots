//! Crash soak for the disk buffer.
//!
//! The parent process repeatedly starts a child that writes and reads through a disk buffer,
//! SIGKILLs it at a random point, then reopens the buffer and drains it. Every event the writer
//! reported as delivered must come back either from the child's own reads or from the drain.
//!
//! Usage: `cargo run --release --example crash_soak -- [--rounds N] [--seed S] [--dir PATH]`

use std::{
    collections::BTreeSet,
    env, fmt,
    io::{BufRead, BufReader, Write},
    path::PathBuf,
    process::{Command, Stdio},
    sync::{Arc, Mutex},
    time::{Duration, Instant},
};

use bytes::{Buf, BufMut};
use diskbuf::{
    Bufferable, BufferUsageHandle, EventCount,
    encoding::FixedEncodable,
    variants::disk_v2::{Buffer, DiskBufferConfigBuilder},
    vcommon::finalization::{
        AddBatchNotifier, BatchNotifier, BatchStatus, EventFinalizer, EventFinalizers,
        Finalizable, MergeFinalizable,
    },
};

#[derive(Debug)]
struct Rec {
    first: u64,
    events: u32,
    payload_len: u32,
    finalizers: EventFinalizers,
}

impl Rec {
    fn new(first: u64, events: u32, payload_len: u32) -> Self {
        Self {
            first,
            events,
            payload_len,
            finalizers: EventFinalizers::default(),
        }
    }
}

fn pattern_byte(first: u64, i: u32) -> u8 {
    (first.wrapping_mul(31).wrapping_add(u64::from(i)) & 0xff) as u8
}

#[derive(Debug)]
struct CodecError(&'static str);

impl fmt::Display for CodecError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.0)
    }
}

impl std::error::Error for CodecError {}

impl FixedEncodable for Rec {
    type EncodeError = CodecError;
    type DecodeError = CodecError;

    fn encode<B: BufMut>(self, buffer: &mut B) -> Result<(), Self::EncodeError> {
        buffer.put_u64(self.first);
        buffer.put_u32(self.events);
        buffer.put_u32(self.payload_len);
        for i in 0..self.payload_len {
            buffer.put_u8(pattern_byte(self.first, i));
        }
        Ok(())
    }

    fn encoded_size(&self) -> Option<usize> {
        Some(16 + self.payload_len as usize)
    }

    fn decode<B: Buf + Clone>(mut buffer: B) -> Result<Self, Self::DecodeError> {
        if buffer.remaining() < 16 {
            return Err(CodecError("short record"));
        }
        let first = buffer.get_u64();
        let events = buffer.get_u32();
        let payload_len = buffer.get_u32();
        if buffer.remaining() != payload_len as usize {
            return Err(CodecError("payload length mismatch"));
        }
        for i in 0..payload_len {
            if buffer.get_u8() != pattern_byte(first, i) {
                return Err(CodecError("payload mismatch"));
            }
        }
        Ok(Rec::new(first, events, payload_len))
    }
}

impl AddBatchNotifier for Rec {
    fn add_batch_notifier(&mut self, batch: BatchNotifier) {
        self.finalizers.add(EventFinalizer::new(batch));
    }
}

impl Finalizable for Rec {
    fn take_finalizers(&mut self) -> EventFinalizers {
        std::mem::take(&mut self.finalizers)
    }
}

impl MergeFinalizable for Rec {
    fn merge_finalizers(&mut self, finalizers: EventFinalizers) {
        self.finalizers.merge(finalizers);
    }
}

impl EventCount for Rec {
    fn event_count(&self) -> usize {
        self.events as usize
    }
}

impl Bufferable for Rec {}

/// Small deterministic PRNG so runs are reproducible from `--seed`.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    fn range(&mut self, lo: u64, hi: u64) -> u64 {
        lo + self.next() % (hi - lo)
    }
}

fn config_for(dir: &PathBuf) -> diskbuf::variants::disk_v2::DiskBufferConfig<diskbuf::variants::disk_v2::ProductionFilesystem> {
    DiskBufferConfigBuilder::from_path(dir.clone())
        .max_data_file_size(4 * 1024 * 1024)
        .max_record_size(1024 * 1024)
        .max_buffer_size(512 * 1024 * 1024)
        .build()
        .expect("valid config")
}

/// Child: writes and reads until it is killed.
async fn child(dir: PathBuf, seed: u64, start: u64) {
    let (mut writer, mut reader) = Buffer::<Rec>::from_config(config_for(&dir), BufferUsageHandle::noop())
        .await
        .expect("open buffer");
    let out = Arc::new(Mutex::new(std::io::stdout()));

    let rout = Arc::clone(&out);
    let mut rrng = Rng(seed ^ 0x9e37_79b9_7f4a_7c15);
    tokio::spawn(async move {
        loop {
            match reader.next().await {
                Ok(Some(rec)) => {
                    {
                        let mut o = rout.lock().unwrap();
                        writeln!(o, "R {} {}", rec.first, rec.events).unwrap();
                        o.flush().unwrap();
                    }
                    drop(rec);
                    if rrng.range(0, 8) == 0 {
                        tokio::time::sleep(Duration::from_micros(rrng.range(50, 400))).await;
                    }
                }
                Ok(None) => break,
                Err(e) => {
                    eprintln!("reader error: {e}");
                }
            }
        }
    });

    let mut rng = Rng(seed);
    let mut seq = start;
    loop {
        let events = rng.range(1, 5) as u32;
        let payload = rng.range(48, 1400) as u32;
        let mut rec = Rec::new(seq, events, payload);
        let (batch, receiver) = BatchNotifier::new_with_receiver();
        rec.add_batch_notifier(batch);
        let wout = Arc::clone(&out);
        let first = seq;
        tokio::spawn(async move {
            if receiver.await == BatchStatus::Delivered {
                let mut o = wout.lock().unwrap();
                writeln!(o, "A {first} {events}").unwrap();
                o.flush().unwrap();
            }
        });
        writer.write_record(rec).await.expect("write");
        seq += u64::from(events);
        if rng.range(0, 48) == 0 {
            writer.flush().await.expect("flush");
        }
        if rng.range(0, 256) == 0 {
            tokio::task::yield_now().await;
        }
    }
}

struct RoundResult {
    acked: usize,
    lost: Vec<u64>,
    replayed: usize,
    out_of_order: usize,
    recovery: Duration,
    ran: Duration,
}

async fn drain(dir: &PathBuf) -> (Vec<u64>, Duration) {
    let t0 = Instant::now();
    let (mut writer, mut reader) = Buffer::<Rec>::from_config(config_for(dir), BufferUsageHandle::noop())
        .await
        .expect("reopen buffer");
    let recovery = t0.elapsed();
    writer.close();
    drop(writer);
    let mut seen = Vec::new();
    loop {
        match reader.next().await {
            Ok(Some(rec)) => seen.push(rec.first),
            Ok(None) => break,
            Err(e) => eprintln!("drain read error: {e}"),
        }
    }
    reader.finish().await.expect("finish");
    (seen, recovery)
}

fn round(dir: &PathBuf, seed: u64, round_no: u64, rng: &mut Rng) -> RoundResult {
    let exe = env::current_exe().unwrap();
    let start = round_no * 1_000_000_000 + 1;
    let mut child = Command::new(exe)
        .arg("--child")
        .arg(dir)
        .arg(seed.to_string())
        .arg(start.to_string())
        .stdout(Stdio::piped())
        .spawn()
        .expect("spawn child");
    let stdout = child.stdout.take().unwrap();
    let lines = std::thread::spawn(move || {
        let mut acked = BTreeSet::new();
        let mut read = BTreeSet::new();
        for line in BufReader::new(stdout).lines() {
            let Ok(line) = line else { break };
            let mut it = line.split_whitespace();
            match (it.next(), it.next().and_then(|v| v.parse::<u64>().ok())) {
                (Some("A"), Some(v)) => {
                    acked.insert(v);
                }
                (Some("R"), Some(v)) => {
                    read.insert(v);
                }
                _ => {}
            }
        }
        (acked, read)
    });
    let started = Instant::now();
    std::thread::sleep(Duration::from_millis(rng.range(150, 900)));
    child.kill().expect("kill child");
    let ran = started.elapsed();
    child.wait().unwrap();
    let (acked, read) = lines.join().unwrap();

    let rt = tokio::runtime::Runtime::new().unwrap();
    let (replay, recovery) = rt.block_on(drain(dir));
    let mut out_of_order = 0;
    for w in replay.windows(2) {
        if w[1] <= w[0] {
            out_of_order += 1;
        }
    }
    let replay_set: BTreeSet<u64> = replay.iter().copied().collect();
    let lost: Vec<u64> = acked
        .iter()
        .filter(|s| !read.contains(s) && !replay_set.contains(s))
        .copied()
        .collect();
    RoundResult {
        acked: acked.len(),
        lost,
        replayed: replay.len(),
        out_of_order,
        recovery,
        ran,
    }
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.get(1).map(String::as_str) == Some("--child") {
        let dir = PathBuf::from(&args[2]);
        let seed: u64 = args[3].parse().unwrap();
        let start: u64 = args[4].parse().unwrap();
        let rt = tokio::runtime::Builder::new_multi_thread()
            .worker_threads(2)
            .enable_all()
            .build()
            .unwrap();
        rt.block_on(child(dir, seed, start));
        return;
    }

    let mut rounds = 6u64;
    let mut seed = 1u64;
    let mut dir: Option<PathBuf> = None;
    let mut i = 1;
    while i < args.len() {
        match args[i].as_str() {
            "--rounds" => {
                rounds = args[i + 1].parse().unwrap();
                i += 1;
            }
            "--seed" => {
                seed = args[i + 1].parse().unwrap();
                i += 1;
            }
            "--dir" => {
                dir = Some(PathBuf::from(&args[i + 1]));
                i += 1;
            }
            other => panic!("unknown argument {other}"),
        }
        i += 1;
    }
    let tmp = env::temp_dir().join(format!("diskbuf-soak-{}-{seed}", std::process::id()));
    let dir = dir.unwrap_or(tmp);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();

    let mut rng = Rng(seed.wrapping_mul(0x2545_f491_4f6c_dd1d) | 1);
    let mut total_lost = 0usize;
    let mut total_acked = 0usize;
    let mut total_ooo = 0usize;
    let mut total_ran = Duration::ZERO;
    for r in 0..rounds {
        let res = round(&dir, seed.wrapping_add(r * 7919), r + 1, &mut rng);
        total_lost += res.lost.len();
        total_acked += res.acked;
        total_ooo += res.out_of_order;
        total_ran += res.ran;
        println!(
            "round {:>2}: acked_records={} replayed={} lost_acked={} out_of_order={} reopen_ms={:.1}",
            r + 1,
            res.acked,
            res.replayed,
            res.lost.len(),
            res.out_of_order,
            res.recovery.as_secs_f64() * 1000.0
        );
        if let Some(first) = res.lost.first() {
            println!("          first lost record starts at event {first}");
        }
    }
    println!(
        "total: acked_records={total_acked} lost_acked={total_lost} out_of_order={total_ooo} acked_per_sec={:.0}",
        total_acked as f64 / total_ran.as_secs_f64()
    );
    let _ = std::fs::remove_dir_all(&dir);
}
