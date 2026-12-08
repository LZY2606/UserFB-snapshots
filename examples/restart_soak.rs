//! Restart soak workload for the BitCask engine.
//!
//! Simulates a node that keeps appending log entries and rewriting a few
//! metadata keys, flushing regularly, and restarting every so often. Each
//! restart opens the engine with `BitCask::new_maybe_compact`, the same way
//! the toyDB server does.
//!
//!   restart_soak run   <db-file> <profile>
//!   restart_soak check <db-file> <profile> <acked-ops>
//!
//! `run` prints `ack <n>` after every successful flush (the first n operations
//! are durable from then on) and a summary line at the end. `check` reopens the
//! database the same way a restarted node would and compares every key with
//! the operations that were acknowledged, allowing any later unacknowledged
//! operation to have landed as well.
//!
//! A profile is `name:key=value,...`, e.g.
//! `hotcold:base=1500,cycles=8,cold=120,hot=400,hk=6,del=0.03,vlen=96,hlen=24,flush=20,frac=0.15,minb=4096,seed=7`
//! or `uniform:keys=600,cycles=8,ops=700,del=0.1,vlen=64,flush=20,frac=0.15,minb=4096,seed=7`.

use std::collections::{BTreeMap, HashMap};
use std::io::Write as _;
use std::path::PathBuf;

use toydb::storage::{BitCask, Engine as _};

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn below(&mut self, n: u64) -> u64 {
        self.next() % n.max(1)
    }
    fn chance(&mut self, p: f64) -> bool {
        (self.next() % 1_000_000) as f64 / 1_000_000.0 < p
    }
}

#[derive(Clone)]
enum Op {
    Set(Vec<u8>, Vec<u8>),
    Delete(Vec<u8>),
}

impl Op {
    fn key(&self) -> &[u8] {
        match self {
            Op::Set(k, _) | Op::Delete(k) => k,
        }
    }
    fn encoded_len(&self) -> u64 {
        match self {
            Op::Set(k, v) => 8 + k.len() as u64 + v.len() as u64,
            Op::Delete(k) => 8 + k.len() as u64,
        }
    }
}

struct Profile {
    name: String,
    params: HashMap<String, String>,
}

impl Profile {
    fn parse(s: &str) -> Profile {
        let (name, rest) = s.split_once(':').unwrap_or((s, ""));
        let params = rest
            .split(',')
            .filter(|kv| !kv.is_empty())
            .map(|kv| {
                let (k, v) = kv.split_once('=').expect("bad profile parameter");
                (k.to_string(), v.to_string())
            })
            .collect();
        Profile { name: name.to_string(), params }
    }
    fn u(&self, key: &str, default: u64) -> u64 {
        self.params.get(key).map_or(default, |v| v.parse().expect("bad number"))
    }
    fn f(&self, key: &str, default: f64) -> f64 {
        self.params.get(key).map_or(default, |v| v.parse().expect("bad number"))
    }
}

fn value(rng: &mut Rng, tag: &str, op: usize, len: u64) -> Vec<u8> {
    let mut v = format!("{tag}@{op}#").into_bytes();
    while (v.len() as u64) < len {
        v.push(b'a' + (rng.below(26) as u8));
    }
    v
}

/// The generated workload: cycles of operations, with a flush after every
/// `flush` operations and at the end of each cycle, and a restart in between.
struct Workload {
    cycles: Vec<Vec<Op>>,
    flush: usize,
    frac: f64,
    minb: u64,
}

fn generate(p: &Profile) -> Workload {
    let mut rng = Rng(p.u("seed", 7).wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1);
    let mut cycles = Vec::new();
    let mut op = 0usize;
    match p.name.as_str() {
        "hotcold" => {
            let (base, ncycles, cold, hot, hk) =
                (p.u("base", 1500), p.u("cycles", 8), p.u("cold", 120), p.u("hot", 400), p.u("hk", 6));
            let (del, vlen, hlen) = (p.f("del", 0.03), p.u("vlen", 96), p.u("hlen", 24));
            let mut next_entry = 0u64;
            let mut first = Vec::new();
            for _ in 0..base {
                let k = format!("entry/{next_entry:010}").into_bytes();
                first.push(Op::Set(k, value(&mut rng, "e", op, vlen)));
                next_entry += 1;
                op += 1;
            }
            cycles.push(first);
            for _ in 0..ncycles {
                let mut ops = Vec::new();
                let total = cold + hot;
                let mut cold_left = cold;
                for i in 0..total {
                    let remaining = total - i;
                    if cold_left > 0 && rng.below(remaining) < cold_left {
                        cold_left -= 1;
                        if next_entry > base && rng.chance(del) {
                            // Drop the most recent entry, like a log truncation.
                            next_entry -= 1;
                            ops.push(Op::Delete(format!("entry/{next_entry:010}").into_bytes()));
                        } else {
                            let k = format!("entry/{next_entry:010}").into_bytes();
                            ops.push(Op::Set(k, value(&mut rng, "e", op, vlen)));
                            next_entry += 1;
                        }
                    } else {
                        let h = rng.below(hk);
                        let k = format!("meta/{h:02}").into_bytes();
                        ops.push(Op::Set(k, value(&mut rng, "m", op, hlen)));
                    }
                    op += 1;
                }
                cycles.push(ops);
            }
        }
        "uniform" => {
            let (keys, ncycles, nops) = (p.u("keys", 600), p.u("cycles", 8), p.u("ops", 700));
            let (del, vlen) = (p.f("del", 0.1), p.u("vlen", 64));
            let mut first = Vec::new();
            for k in 0..keys {
                let key = format!("key/{k:08}").into_bytes();
                first.push(Op::Set(key, value(&mut rng, "u", op, vlen)));
                op += 1;
            }
            cycles.push(first);
            for _ in 0..ncycles {
                let mut ops = Vec::new();
                for _ in 0..nops {
                    let key = format!("key/{:08}", rng.below(keys)).into_bytes();
                    if rng.chance(del) {
                        ops.push(Op::Delete(key));
                    } else {
                        let len = vlen / 2 + rng.below(vlen);
                        ops.push(Op::Set(key, value(&mut rng, "u", op, len)));
                    }
                    op += 1;
                }
                cycles.push(ops);
            }
        }
        other => panic!("unknown profile {other}"),
    }
    Workload {
        cycles,
        flush: p.u("flush", 20) as usize,
        frac: p.f("frac", 0.15),
        minb: p.u("minb", 4096),
    }
}

fn open(path: &PathBuf, w: &Workload) -> BitCask {
    BitCask::new_maybe_compact(path.clone(), w.frac, w.minb).expect("open failed")
}

fn dir_bytes(path: &PathBuf) -> u64 {
    let dir = path.parent().expect("no parent");
    std::fs::read_dir(dir)
        .expect("read_dir")
        .filter_map(|e| e.ok())
        .filter_map(|e| e.metadata().ok())
        .filter(|m| m.is_file())
        .map(|m| m.len())
        .sum()
}

fn run(path: PathBuf, w: &Workload) {
    let mut out = std::io::stdout().lock();
    let mut live: BTreeMap<Vec<u8>, u64> = BTreeMap::new();
    let (mut done, mut user_bytes, mut reclaim_misses) = (0usize, 0u64, 0u64);
    for (c, ops) in w.cycles.iter().enumerate() {
        let before = dir_bytes(&path);
        let mut engine = open(&path, w);
        if c > 0 {
            // A restart must leave no more garbage than the thresholds allow.
            let live_bytes: u64 = live.values().sum();
            let after = dir_bytes(&path);
            let garbage = after.saturating_sub(live_bytes);
            let was = before.saturating_sub(live_bytes);
            if was >= w.minb && was as f64 >= w.frac * before as f64 && garbage >= w.minb
                && garbage as f64 >= w.frac * after as f64
            {
                reclaim_misses += 1;
            }
        }
        for (i, op) in ops.iter().enumerate() {
            match op {
                Op::Set(k, v) => {
                    engine.set(k, v.clone()).expect("set failed");
                    live.insert(k.clone(), op.encoded_len());
                }
                Op::Delete(k) => {
                    engine.delete(k).expect("delete failed");
                    live.remove(k);
                }
            }
            user_bytes += op.encoded_len();
            done += 1;
            if (i + 1) % w.flush == 0 || i + 1 == ops.len() {
                engine.flush().expect("flush failed");
                writeln!(out, "ack {done}").unwrap();
                out.flush().unwrap();
            }
        }
        drop(engine);
    }
    writeln!(
        out,
        "done ops={done} user_bytes={user_bytes} restarts={} final_dir_bytes={} reclaim_misses={reclaim_misses}",
        w.cycles.len() - 1,
        dir_bytes(&path)
    )
    .unwrap();
}

fn check(path: PathBuf, w: &Workload, acked: usize) {
    // Allowed states per key: the state after the last acknowledged op, or
    // the state after any later op on the same key.
    let all: Vec<&Op> = w.cycles.iter().flatten().collect();
    let mut acked_state: BTreeMap<Vec<u8>, Option<Vec<u8>>> = BTreeMap::new();
    let mut later: BTreeMap<Vec<u8>, Vec<Option<Vec<u8>>>> = BTreeMap::new();
    for (i, op) in all.iter().enumerate() {
        let state = match op {
            Op::Set(_, v) => Some(v.clone()),
            Op::Delete(_) => None,
        };
        if i < acked {
            acked_state.insert(op.key().to_vec(), state);
        } else {
            later.entry(op.key().to_vec()).or_default().push(state);
        }
    }
    let mut engine = open(&path, w);
    let mut found: BTreeMap<Vec<u8>, Vec<u8>> = BTreeMap::new();
    for item in engine.scan(..) {
        let (k, v) = item.expect("scan failed");
        found.insert(k, v);
    }
    let (mut lost, mut resurrected, mut unknown) = (0u64, 0u64, 0u64);
    let keys: std::collections::BTreeSet<Vec<u8>> =
        acked_state.keys().chain(later.keys()).chain(found.keys()).cloned().collect();
    for key in keys {
        let got = found.get(&key).cloned();
        let base = acked_state.get(&key).cloned().unwrap_or(None);
        let ok = got == base || later.get(&key).is_some_and(|l| l.contains(&got));
        if ok {
            continue;
        }
        match (&base, &got) {
            (None, Some(_)) if all.iter().any(|op| op.key() == key.as_slice()) => {
                // Present although the acknowledged state says deleted (or
                // never written): either a deleted key came back or garbage.
                if all[..acked].iter().any(|op| op.key() == key.as_slice()) {
                    resurrected += 1
                } else {
                    unknown += 1
                }
            }
            (Some(_), _) => lost += 1,
            _ => unknown += 1,
        }
    }
    drop(engine);
    println!("check acked={acked} keys={} lost={lost} resurrected={resurrected} unknown={unknown}", found.len());
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 4 {
        eprintln!("usage: {} run|check <db-file> <profile> [acked]", args[0]);
        std::process::exit(2);
    }
    let path = PathBuf::from(&args[2]);
    let w = generate(&Profile::parse(&args[3]));
    match args[1].as_str() {
        "run" => run(path, &w),
        "check" => check(path, &w, args.get(4).map_or(0, |a| a.parse().expect("acked"))),
        other => panic!("unknown mode {other}"),
    }
}
