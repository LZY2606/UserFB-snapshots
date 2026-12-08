//! Simulates a power loss in the middle of a multi-threaded write workload.
//!
//! A child process runs the workload against a file system that tracks which
//! bytes were made durable, then exits without shutting the engine down. The
//! parent cuts every file back to its durable length, reopens the engine and
//! checks what survived.

mod fs;

use std::process::Command;
use std::sync::Arc;
use std::time::{Duration, Instant};

use raft_engine::{Config, Engine, LogBatch, ReadableSize};

struct Args {
    dir: String,
    threads: u64,
    writes: u64,
    sync_pct: u64,
    file_kb: u64,
    value: usize,
    latency_us: u64,
    seed: u64,
    child: bool,
}

fn parse() -> Args {
    let mut a = Args {
        dir: String::new(),
        threads: 8,
        writes: 300,
        sync_pct: 50,
        file_kb: 256,
        value: 512,
        latency_us: 2000,
        seed: 1,
        child: false,
    };
    let v: Vec<String> = std::env::args().collect();
    let mut i = 1;
    while i < v.len() {
        let val = || v.get(i + 1).cloned().unwrap_or_default();
        match v[i].as_str() {
            "--dir" => a.dir = val(),
            "--threads" => a.threads = val().parse().unwrap(),
            "--writes" => a.writes = val().parse().unwrap(),
            "--sync-pct" => a.sync_pct = val().parse().unwrap(),
            "--file-kb" => a.file_kb = val().parse().unwrap(),
            "--value" => a.value = val().parse().unwrap(),
            "--latency-us" => a.latency_us = val().parse().unwrap(),
            "--seed" => a.seed = val().parse().unwrap(),
            "--child" => {
                a.child = true;
                i += 1;
                continue;
            }
            other => panic!("unknown argument {other}"),
        }
        i += 2;
    }
    if a.dir.is_empty() {
        a.dir = std::env::temp_dir()
            .join(format!("powerloss-{}", std::process::id()))
            .to_string_lossy()
            .into_owned();
    }
    a
}

fn mix(mut x: u64) -> u64 {
    x ^= x >> 33;
    x = x.wrapping_mul(0xff51afd7ed558ccd);
    x ^= x >> 33;
    x = x.wrapping_mul(0xc4ceb9fe1a85ec53);
    x ^ (x >> 33)
}

fn key(i: u64) -> Vec<u8> {
    i.to_be_bytes().to_vec()
}

fn value(seed: u64, t: u64, i: u64, len: usize) -> Vec<u8> {
    let mut x = mix(seed ^ (t << 40) ^ i) | 1;
    (0..len)
        .map(|_| {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            x as u8
        })
        .collect()
}

fn wants_sync(a: &Args, t: u64, i: u64) -> bool {
    mix(a.seed.wrapping_mul(31) ^ (t << 32) ^ i) % 100 < a.sync_pct
}

fn config(a: &Args) -> Config {
    Config {
        dir: a.dir.clone(),
        target_file_size: ReadableSize::kb(a.file_kb),
        purge_threshold: ReadableSize::mb(1024),
        enable_log_recycle: false,
        ..Default::default()
    }
}

fn child(a: Args) {
    let fs = Arc::new(fs::SharedFs::new(Duration::from_micros(a.latency_us)));
    let engine = Arc::new(Engine::open_with_file_system(config(&a), fs.clone()).unwrap());
    let a = Arc::new(a);
    let start = Instant::now();
    let handles: Vec<_> = (0..a.threads)
        .map(|t| {
            let engine = engine.clone();
            let a = a.clone();
            std::thread::spawn(move || {
                let (mut last, mut last_sync) = (-1i64, -1i64);
                let mut syncs = 0u64;
                for i in 0..a.writes {
                    let mut b = LogBatch::default();
                    b.put(t + 1, key(i), value(a.seed, t, i, a.value)).unwrap();
                    let s = wants_sync(&a, t, i);
                    engine.write(&mut b, s).unwrap();
                    last = i as i64;
                    if s {
                        last_sync = i as i64;
                        syncs += 1;
                    }
                }
                (last, last_sync, syncs)
            })
        })
        .collect();
    let mut sync_writes = 0;
    for (t, h) in handles.into_iter().enumerate() {
        let (last, last_sync, s) = h.join().unwrap();
        sync_writes += s;
        println!("ACK {t} {last} {last_sync}");
    }
    let el = start.elapsed();
    println!("SYNC_WRITES {sync_writes}");
    println!("FSYNCS {}", fs.sync_count());
    println!("ELAPSED_MS {:.1}", el.as_secs_f64() * 1000.0);
    for (p, len) in fs.fs.durable_lengths() {
        println!("LEN {len} {}", p.display());
    }
    // Power goes out: no shutdown, nothing more reaches the disk.
    std::process::exit(0);
}

fn main() {
    let a = parse();
    if a.child {
        return child(a);
    }
    let _ = std::fs::remove_dir_all(&a.dir);
    let mut cmd = Command::new(std::env::current_exe().unwrap());
    cmd.args(std::env::args().skip(1)).arg("--dir").arg(&a.dir).arg("--child");
    let out = cmd.output().unwrap();
    if !out.status.success() {
        eprintln!("{}", String::from_utf8_lossy(&out.stderr));
        std::process::exit(2);
    }
    let text = String::from_utf8_lossy(&out.stdout);
    let mut acks = vec![];
    let mut lens = vec![];
    let (mut sync_writes, mut fsyncs, mut elapsed) = (0u64, 0u64, 0f64);
    for line in text.lines() {
        let f: Vec<&str> = line.splitn(3, ' ').collect();
        match f[0] {
            "ACK" => {
                let r: Vec<i64> = line.split(' ').skip(1).map(|x| x.parse().unwrap()).collect();
                acks.push((r[0] as u64, r[1], r[2]));
            }
            "SYNC_WRITES" => sync_writes = f[1].parse().unwrap(),
            "FSYNCS" => fsyncs = f[1].parse().unwrap(),
            "ELAPSED_MS" => elapsed = f[1].parse().unwrap(),
            "LEN" => lens.push((std::path::PathBuf::from(f[2]), f[1].parse::<usize>().unwrap())),
            _ => {}
        }
    }
    fs::power_loss(&lens);

    let engine = match Engine::open(config(&a)) {
        Ok(e) => e,
        Err(e) => {
            println!("reopen after power loss failed: {e}");
            std::process::exit(1);
        }
    };
    let (mut lost, mut holes, mut wrong) = (0, 0, 0);
    for (t, last, last_sync) in acks {
        let mut prefix = 0i64;
        while prefix <= last {
            match engine.get(t + 1, &key(prefix as u64)) {
                Some(v) if v == value(a.seed, t, prefix as u64, a.value) => prefix += 1,
                Some(_) => {
                    wrong += 1;
                    break;
                }
                None => break,
            }
        }
        if prefix <= last_sync {
            lost += 1;
            println!(
                "thread {t}: synced write #{last_sync} was acknowledged, but only #0..#{} survived without a gap",
                prefix - 1
            );
        }
        for i in prefix..=last {
            if engine.get(t + 1, &key(i as u64)).is_some() {
                holes += 1;
                println!("thread {t}: write #{} missing but later write #{i} survived", prefix);
                break;
            }
        }
    }
    let total = a.threads * a.writes;
    println!(
        "{total} writes ({sync_writes} synced) in {elapsed:.0} ms, {:.0} writes/s, {fsyncs} fsyncs, {:.2} fsyncs per synced write",
        total as f64 * 1000.0 / elapsed,
        fsyncs as f64 / sync_writes.max(1) as f64
    );
    println!("threads with lost synced writes: {lost}, threads with holes: {holes}, wrong values: {wrong}");
    drop(engine);
    let _ = std::fs::remove_dir_all(&a.dir);
    if lost + holes + wrong > 0 {
        std::process::exit(1);
    }
}
