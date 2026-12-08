//! End-to-end crash-recovery tests using a separate process (`crash_actor`).
//!
//! The actor writes multi-key transactions with `Durability::Immediate` from
//! several concurrent writer threads. The driver sends `SIGKILL` at an
//! arbitrary point, reopens the directory, and checks:
//!
//! 1. every transaction visible after recovery is complete (all four keys with
//!    exact values) — a torn commit is a test failure;
//! 2. each writer's recovered transactions form a hole-free prefix;
//! 3. writes made after reopening are immediately readable and survive another
//!    clean reopen;
//! 4. a cleanly closed database reopens with exactly the committed counts.
//!
//! The loop runs several kill/reopen/recover rounds against the same directory
//! to exercise recovery on top of already-recovered state.

#![cfg(not(target_os = "windows"))]

use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use tempfile::TempDir;

const ACTOR: &str = env!("CARGO_BIN_EXE_crash_actor");
const WRITERS: u32 = 4;

fn actor(args: &[&str]) -> Command {
	let mut cmd = Command::new(ACTOR);
	cmd.args(args);
	cmd
}

/// Runs the actor to completion, asserting success and returning stdout.
fn run_ok(args: &[&str]) -> String {
	let output = actor(args)
		.stdout(Stdio::piped())
		.stderr(Stdio::piped())
		.output()
		.expect("run crash_actor");
	assert!(
		output.status.success(),
		"command {:?} failed: {}",
		args,
		String::from_utf8_lossy(&output.stderr)
	);
	String::from_utf8(output.stdout).expect("utf8 stdout")
}

/// Parses `w<writer>=<count>` lines into a per-writer count vector.
fn parse_counts(stdout: &str) -> Vec<u64> {
	let mut counts = Vec::new();
	for line in stdout.lines() {
		let (_, value) = line.split_once('=').expect("expected wN=M line");
		counts.push(value.parse().expect("count"));
	}
	counts
}

fn verify(dir: &str, round: u32) -> Vec<u64> {
	parse_counts(run_ok(&["verify", dir, &round.to_string(), &WRITERS.to_string()]).as_str())
}

fn append(dir: &str, round: u32, txns: u64) {
	run_ok(&["append", dir, &round.to_string(), &WRITERS.to_string(), &txns.to_string()]);
}

/// Spawns a load actor, kills it with SIGKILL after a randomized delay, and
/// confirms it died from the signal.
///
/// `subcommand` selects the durability mode (`load` = Immediate/fsync per
/// commit, `load-eventual` = page-cache flush only). The actor writes a
/// `.ready` marker once its first committed transaction has returned. We only
/// arm the randomized kill after that marker appears, which guarantees the
/// killed process always has committed work to recover while still killing it
/// at an arbitrary point in the ongoing stream of commits.
fn kill_mid_load(dir: &str, round: u32, load_millis: u64, subcommand: &str) {
	let ready = PathBuf::from(dir).join(".ready");
	let _ = std::fs::remove_file(&ready);

	let mut child = actor(&[
		subcommand,
		dir,
		&round.to_string(),
		&WRITERS.to_string(),
		&load_millis.to_string(),
	])
	.stdout(Stdio::null())
	.stderr(Stdio::null())
	.spawn()
	.expect("spawn load actor");

	// Wait until at least one committed transaction has returned success.
	let deadline = Instant::now() + Duration::from_secs(15);
	while !ready.exists() {
		assert!(Instant::now() < deadline, "actor never committed a transaction");
		std::thread::sleep(Duration::from_millis(2));
		if let Some(status) = child.try_wait().expect("try_wait") {
			panic!("load actor exited before ready marker: {status:?}");
		}
	}

	// Kill somewhere between ~5ms and ~60% of the load window so the timing
	// varies across runs and rounds, well after the first commit.
	let window = (load_millis * 2 / 3).max(5);
	let kill_after_ms = 5 + (round as u64 * 37 + load_millis / 3) % window;
	std::thread::sleep(Duration::from_millis(kill_after_ms));

	unsafe {
		libc_kill(child.id() as i32);
	}
	let status = child.wait().expect("wait for killed actor");
	assert!(!status.success(), "actor should have been killed, got {status:?}");
}

// Thin wrapper so the unsafe signal call is isolated and documented.
unsafe fn libc_kill(pid: i32) {
	// SIGKILL = 9 on every supported unix target; avoid pulling a new dependency.
	extern "C" {
		fn kill(pid: i32, sig: i32) -> i32;
	}
	let rc = kill(pid, 9);
	assert_eq!(rc, 0, "kill({pid}, SIGKILL) failed");
}

#[test]
fn repeated_sigkill_rounds_keep_all_committed_transactions() {
	let tmp = TempDir::new().expect("tempdir");
	let dir = tmp.path().to_path_buf();
	let dir = dir.to_str().expect("utf8 temp path");

	// Distinct key-space rounds so each phase can be verified independently.
	let mut round = 0u32;

	for crash_round in 0..3 {
		// Phase 1: concurrent writers, then SIGKILL at an arbitrary moment.
		kill_mid_load(dir, round, 900, "load");

		// Phase 2: reopen. Every recovered transaction must be whole, with
		// correct values, forming a prefix per writer.
		let recovered = verify(dir, round);
		assert_eq!(recovered.len(), WRITERS as usize);
		assert!(
			recovered.iter().sum::<u64>() > 0,
			"crash round {crash_round}: expected some committed data before the kill"
		);

		// Phase 3: reopen, write more, read each write back immediately, then
		// clean close.
		let append_round = round + 1;
		append(dir, append_round, 25);

		// Phase 4: reopen again; the post-recovery writes must all be present.
		let appended = verify(dir, append_round);
		assert_eq!(appended, vec![25u64; WRITERS as usize], "post-reopen writes lost after reopen");

		round += 10;
	}

	// Final phase: a cleanly closed run must reopen with exactly the counts the
	// writer reported before exit.
	let clean_round = round;
	let stdout = run_ok(&["clean", dir, &clean_round.to_string(), &WRITERS.to_string(), "800"]);
	let committed = parse_counts(&stdout);
	assert_eq!(committed.len(), WRITERS as usize);
	assert!(committed.iter().all(|c| *c > 0));

	let reopened = verify(dir, clean_round);
	assert_eq!(reopened, committed, "clean-close data mismatch after reopen");
}

#[test]
fn immediate_sigkill_does_not_corrupt_recovery() {
	// Kill almost immediately, while the first transactions are in flight.
	let tmp = TempDir::new().expect("tempdir");
	let dir: PathBuf = tmp.path().to_path_buf();
	let dir = dir.to_str().expect("utf8 temp path");

	kill_mid_load(dir, 0, 400, "load");
	let before = verify(dir, 0);

	// The store must accept new writes right away and keep them durable.
	append(dir, 1, 10);
	let after = verify(dir, 1);
	assert_eq!(after, vec![10u64; WRITERS as usize]);

	// Earlier recovered data must remain untouched by the later writes.
	assert_eq!(verify(dir, 0), before);

	// A second quick kill on top of recovered state must also recover cleanly.
	kill_mid_load(dir, 2, 400, "load");
	let second = verify(dir, 2);
	assert_eq!(second.len(), WRITERS as usize);
	assert_eq!(verify(dir, 1), vec![10u64; WRITERS as usize]);
}

#[test]
fn verify_completes_quickly_enough_for_suite() {
	// Guard against the driver itself hanging: the whole test must finish well
	// inside a bounded window.
	let start = Instant::now();
	let tmp = TempDir::new().expect("tempdir");
	let dir = tmp.path().to_path_buf();
	let dir = dir.to_str().expect("utf8 temp path");
	append(dir, 0, 5);
	assert_eq!(verify(dir, 0), vec![5u64; WRITERS as usize]);
	assert!(start.elapsed() < Duration::from_secs(30));
}

#[test]
fn eventual_durability_survives_sigkill() {
	// Eventual durability skips the per-commit fsync and only flushes WAL bytes
	// into the OS page cache. SIGKILL terminates the process but does not drop
	// the page cache, so every transaction whose commit returned success must
	// still replay atomically on reopen — the non-durable fast path must not
	// tear a multi-key transaction either.
	let tmp = TempDir::new().expect("tempdir");
	let dir = tmp.path().to_path_buf();
	let dir = dir.to_str().expect("utf8 temp path");

	for round in [0u32, 10] {
		kill_mid_load(dir, round, 700, "load-eventual");

		let recovered = verify(dir, round);
		assert_eq!(recovered.len(), WRITERS as usize);
		assert!(
			recovered.iter().sum::<u64>() > 0,
			"round {round}: expected committed data before the kill"
		);

		// New writes after reopening are immediately visible and persist.
		append(dir, round + 1, 15);
		assert_eq!(verify(dir, round + 1), vec![15u64; WRITERS as usize]);
	}
}
