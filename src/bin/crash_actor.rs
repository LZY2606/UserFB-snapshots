//! Crash-recovery actor used by the `crash_recovery` integration test.
//!
//! This is a standalone process so the test driver can terminate it with
//! `kill -9` at an arbitrary point. Every write uses
//! `Durability::Immediate`, so any transaction whose commit returned success
//! must survive the kill.
//!
//! Keys are deterministic: `k | round(BE u32) | writer(BE u32) | txn(BE u64) |
//! i(u8)`, with `i` in 0..4. Each writer commits transactions sequentially, so
//! after recovery its committed transactions must form a hole-free prefix with
//! all four keys and exactly the right values.
//!
//! Subcommands:
//! - `load   <dir> <round> <writers> <millis>`: write until the deadline
//! - `verify <dir> <round> <writers>`: assert prefix completeness, atomicity
//!   and value correctness, print `w<writer>=<count>` per writer
//! - `append <dir> <round> <writers> <txns>`: reopen, write more, read each
//!   write back immediately, clean close
//! - `clean  <dir> <round> <writers> <millis>`: like load but exits and closes
//!   cleanly when the deadline expires

use std::path::PathBuf;
use std::process::ExitCode;
use std::sync::Arc;
use std::time::{Duration, Instant};

use surrealkv::{Durability, LSMIterator, Options, Tree, TreeBuilder};

const KEYS_PER_TXN: usize = 4;
const VALUE_LEN: usize = 128;

fn options(path: PathBuf) -> Options {
	let mut opts = Options::new().with_path(path).with_max_memtable_size(256 * 1024);
	opts.level0_max_files = 2;
	opts.max_bytes_for_level = 1024 * 1024;
	opts.level_multiplier = 4.0;
	opts.memtable_stall_threshold = 4;
	opts.l0_stall_threshold = 16;
	opts
}

fn make_key(round: u32, writer: u32, txn: u64, i: u8) -> Vec<u8> {
	let mut key = Vec::with_capacity(1 + 4 + 4 + 8 + 1);
	key.push(b'k');
	key.extend_from_slice(&round.to_be_bytes());
	key.extend_from_slice(&writer.to_be_bytes());
	key.extend_from_slice(&txn.to_be_bytes());
	key.push(i);
	key
}

fn make_value(round: u32, writer: u32, txn: u64, i: u8) -> Vec<u8> {
	let mut v = format!("r{round}-w{writer}-t{txn}-i{i}-").into_bytes();
	v.resize(VALUE_LEN, b'.');
	v
}

fn open(path: &str) -> Tree {
	TreeBuilder::with_options(options(PathBuf::from(path))).build().expect("open")
}

/// Marker file created after the first durable transaction succeeds. The test
/// driver waits for it before sending SIGKILL so a killed process always has at
/// least one committed transaction to recover.
fn ready_path(db_path: &str) -> PathBuf {
	PathBuf::from(db_path).join(".ready")
}

async fn load(
	path: &str,
	round: u32,
	writers: u32,
	millis: u64,
	clean: bool,
	durability: Durability,
) -> ExitCode {
	let tree = Arc::new(open(path));

	// The package's main tokio dependency does not enable the multi-thread
	// scheduler, so each OS writer thread gets its own current-thread runtime.
	// The threads still run concurrently and contend on the real commit path.
	let mut handles = Vec::new();
	for writer in 0..writers {
		let tree = Arc::clone(&tree);
		let ready = ready_path(path);
		handles.push(std::thread::spawn(move || {
			let rt = tokio::runtime::Builder::new_current_thread()
				.enable_time()
				.build()
				.expect("writer runtime");
			rt.block_on(async move {
				let mut txn_count = 0u64;
				let deadline = Instant::now() + Duration::from_millis(millis);
				while Instant::now() < deadline {
					let mut txn = tree.begin().expect("begin").with_durability(durability);
					for i in 0..KEYS_PER_TXN as u8 {
						txn.set(
							make_key(round, writer, txn_count, i),
							make_value(round, writer, txn_count, i),
						)
						.expect("set");
					}
					txn.commit().await.expect("commit");
					// Signal that at least one committed transaction has
					// returned success, so the test driver only kills after real
					// work is done. Best-effort: an existing marker is fine.
					if txn_count == 0 {
						let _ = std::fs::write(&ready, b"1");
					}
					txn_count += 1;
				}
				txn_count
			})
		}));
	}

	let mut counts = vec![0u64; writers as usize];
	for (writer, handle) in handles.into_iter().enumerate() {
		counts[writer] = handle.join().expect("writer thread");
	}

	if clean {
		let tree = Arc::try_unwrap(tree).ok().expect("tree still shared");
		tree.close().await.expect("clean close");
	}
	// When not clean, the process expects to be killed; drop the tree without
	// closing so no shutdown fsync/flush masks crash behaviour.
	for (writer, count) in counts.iter().enumerate() {
		println!("w{writer}={count}");
	}
	ExitCode::SUCCESS
}

fn verify(path: &str, round: u32, writers: u32) -> ExitCode {
	let tree = open(path);
	let txn = tree.begin().expect("begin");
	let mut failures = 0usize;

	for writer in 0..writers {
		// Walk forward until the first missing transaction; everything before
		// it must be complete (all four keys, exact values).
		let mut txn_id = 0u64;
		loop {
			let mut present = [false; KEYS_PER_TXN];
			for i in 0..KEYS_PER_TXN as u8 {
				if let Some(got) = txn.get(make_key(round, writer, txn_id, i)).expect("get") {
					if got != make_value(round, writer, txn_id, i) {
						eprintln!("WRONG VALUE round={round} writer={writer} txn={txn_id} i={i}");
						failures += 1;
					}
					present[i as usize] = true;
				}
			}
			let any = present.iter().any(|p| *p);
			let all = present.iter().all(|p| *p);
			if !any {
				// First absent transaction: prefix ends here.
				break;
			}
			if !all {
				eprintln!(
					"PARTIAL TRANSACTION round={round} writer={writer} txn={txn_id} keys={present:?}"
				);
				failures += 1;
			}
			txn_id += 1;
		}
		println!("w{writer}={txn_id}");
	}
	drop(txn);

	if failures > 0 {
		eprintln!("verify found {failures} failures");
		ExitCode::FAILURE
	} else {
		ExitCode::SUCCESS
	}
}

async fn append(path: &str, round: u32, writers: u32, txns: u64) -> ExitCode {
	let tree = open(path);

	// Continue writing from txn id 0 for this (fresh) round and read every
	// write back immediately, proving post-reopen writes are visible at once.
	for writer in 0..writers {
		for txn_id in 0..txns {
			let mut txn = tree.begin().expect("begin").with_durability(Durability::Immediate);
			for i in 0..KEYS_PER_TXN as u8 {
				txn.set(make_key(round, writer, txn_id, i), make_value(round, writer, txn_id, i))
					.expect("set");
			}
			txn.commit().await.expect("commit");

			let read = tree.begin().expect("begin");
			for i in 0..KEYS_PER_TXN as u8 {
				let got = read.get(make_key(round, writer, txn_id, i)).expect("get");
				assert_eq!(got.as_deref(), Some(make_value(round, writer, txn_id, i).as_slice()));
			}
			drop(read);
		}
	}

	tree.close().await.expect("close");
	ExitCode::SUCCESS
}

fn dump(path: &str) -> ExitCode {
	let tree = open(path);
	let txn = tree.begin().expect("begin");
	// All keys start with b'k'; bound the whole key space.
	let mut iter = txn.range(vec![b'j'], vec![b'l']).expect("range");
	let mut total = 0usize;
	let mut by_writer = [0usize; 16];
	if iter.seek_first().expect("seek_first") {
		loop {
			let key = iter.key().user_key().to_vec();
			// key = 'k' | round(4) | writer(4) | txn(8) | i(1)
			if key.len() == 18 {
				let writer = u32::from_be_bytes([key[5], key[6], key[7], key[8]]) as usize;
				if writer < by_writer.len() {
					by_writer[writer] += 1;
				}
			}
			total += 1;
			if !iter.next().expect("next") {
				break;
			}
		}
	}
	println!("total={total}");
	for (w, c) in by_writer.iter().enumerate() {
		if *c > 0 {
			println!("w{w}={c}");
		}
	}
	ExitCode::SUCCESS
}

fn main() -> ExitCode {
	let args: Vec<String> = std::env::args().collect();
	let command = args.get(1).map(String::as_str).unwrap_or("");
	let rt = tokio::runtime::Builder::new_current_thread().enable_all().build().expect("runtime");

	match command {
		"load" => {
			let path = args[2].as_str();
			let round: u32 = args[3].parse().expect("round");
			let writers: u32 = args[4].parse().expect("writers");
			let millis: u64 = args[5].parse().expect("millis");
			rt.block_on(load(path, round, writers, millis, false, Durability::Immediate))
		}
		// Like `load` but with Eventual durability (page-cache flush, no per-commit
		// fsync). Under SIGKILL the OS page cache survives, so committed
		// transactions must still recover; this exercises the non-durable fast
		// path end to end.
		"load-eventual" => {
			let path = args[2].as_str();
			let round: u32 = args[3].parse().expect("round");
			let writers: u32 = args[4].parse().expect("writers");
			let millis: u64 = args[5].parse().expect("millis");
			rt.block_on(load(path, round, writers, millis, false, Durability::Eventual))
		}
		"clean" => {
			let path = args[2].as_str();
			let round: u32 = args[3].parse().expect("round");
			let writers: u32 = args[4].parse().expect("writers");
			let millis: u64 = args[5].parse().expect("millis");
			rt.block_on(load(path, round, writers, millis, true, Durability::Immediate))
		}
		"verify" => {
			let path = args[2].as_str();
			let round: u32 = args[3].parse().expect("round");
			let writers: u32 = args[4].parse().expect("writers");
			// Tree's Drop schedules its async close, so verify also needs a
			// runtime context.
			rt.block_on(async move { verify(path, round, writers) })
		}
		"dump" => {
			let path = args[2].as_str();
			rt.block_on(async move { dump(path) })
		}
		"append" => {
			let path = args[2].as_str();
			let round: u32 = args[3].parse().expect("round");
			let writers: u32 = args[4].parse().expect("writers");
			let txns: u64 = args[5].parse().expect("txns");
			rt.block_on(append(path, round, writers, txns))
		}
		other => {
			eprintln!("unknown command: {other:?}");
			ExitCode::FAILURE
		}
	}
}
