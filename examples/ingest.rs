//! Sustained ingest with several writers on one tree.
//!
//! Usage: cargo run --release --example ingest -- [writers] [seconds] [dir]
//!
//! Each writer commits transactions of 4 keys (128 byte values) for the given time, with a
//! small memtable so that flushes and compactions run during the load. Afterwards the tree is
//! reopened and every committed key is read back.

use std::path::PathBuf;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use surrealkv::{Options, TreeBuilder};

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

fn key(writer: usize, txn: usize, i: usize) -> Vec<u8> {
	// Spread writers over the key space so that compactions overlap many tables.
	let n = (txn * KEYS_PER_TXN + i) as u64;
	let mixed = n.wrapping_mul(0x9E37_79B9_7F4A_7C15).rotate_left(17);
	format!("k{:016x}-{:02}", mixed, writer).into_bytes()
}

fn value(writer: usize, txn: usize, i: usize) -> Vec<u8> {
	let mut v = format!("w{writer}-t{txn}-i{i}-").into_bytes();
	v.resize(VALUE_LEN, b'.');
	v
}

fn main() {
	let args: Vec<String> = std::env::args().collect();
	let writers: usize = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(4);
	let secs: f64 = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(5.0);
	let tmp = tempfile::tempdir().expect("tempdir");
	let path = args.get(3).map(PathBuf::from).unwrap_or_else(|| tmp.path().join("db"));

	let rt = tokio::runtime::Builder::new_multi_thread()
		.worker_threads(writers + 2)
		.enable_all()
		.build()
		.expect("runtime");

	rt.block_on(async move {
		let tree = Arc::new(TreeBuilder::with_options(options(path.clone())).build().expect("open"));
		let worst_us = Arc::new(AtomicU64::new(0));
		let slow = Arc::new(AtomicU64::new(0));
		let start = Instant::now();
		let deadline = start + Duration::from_secs_f64(secs);
		let mut handles = Vec::new();
		for w in 0..writers {
			let tree = Arc::clone(&tree);
			let worst_us = Arc::clone(&worst_us);
			let slow = Arc::clone(&slow);
			handles.push(tokio::spawn(async move {
				let mut t = 0usize;
				while Instant::now() < deadline {
					let begin = Instant::now();
					let mut txn = tree.begin().expect("begin");
					for i in 0..KEYS_PER_TXN {
						txn.set(key(w, t, i), value(w, t, i)).expect("set");
					}
					txn.commit().await.expect("commit");
					let took = begin.elapsed();
					worst_us.fetch_max(took.as_micros() as u64, Ordering::Relaxed);
					if took > Duration::from_millis(5) {
						slow.fetch_add(1, Ordering::Relaxed);
					}
					t += 1;
				}
				t
			}));
		}
		let mut done = Vec::new();
		for h in handles {
			done.push(h.await.expect("writer"));
		}
		let elapsed = start.elapsed();
		let total: usize = done.iter().sum();
		println!(
			"ingest: {} writers, {} txns ({} keys) in {:.3}s = {:.0} txn/s",
			writers,
			total,
			total * KEYS_PER_TXN,
			elapsed.as_secs_f64(),
			total as f64 / elapsed.as_secs_f64()
		);
		println!(
			"commit latency: worst {:.1} ms, {} commits over 5 ms",
			worst_us.load(Ordering::Relaxed) as f64 / 1000.0,
			slow.load(Ordering::Relaxed)
		);
		let tree = Arc::try_unwrap(tree).ok().expect("tree still shared");
		tree.close().await.expect("close");

		let tree = TreeBuilder::with_options(options(path.clone())).build().expect("reopen");
		let txn = tree.begin().expect("begin");
		let mut missing = 0usize;
		for (w, &txns) in done.iter().enumerate() {
			for t in 0..txns {
				for i in 0..KEYS_PER_TXN {
					match txn.get(key(w, t, i)).expect("get") {
						Some(v) if v.as_slice() == value(w, t, i).as_slice() => {}
						_ => missing += 1,
					}
				}
			}
		}
		drop(txn);
		tree.close().await.expect("close");
		println!("reopen: {} keys checked, {} missing or wrong", total * KEYS_PER_TXN, missing);
	});
}
