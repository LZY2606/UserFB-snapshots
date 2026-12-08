//! Rebuilds an ingest-like WAL (several queues, a producer that keeps appending and
//! consumers that acknowledge with `truncate` while lagging behind), then reopens it
//! and reports how long the reopen took and what each queue looks like afterwards.
//!
//! Usage:
//!   cargo run --release --example replay_backlog -- [DIR] [QUEUES] [APPENDS] [LAG] [PAYLOAD]
//!
//! DIR is wiped and recreated. Defaults: a temp dir, 6 queues, 200000 appends, a
//! consumer lag of 25000 records per queue and 64-byte payloads.
//! With REOPEN_ONLY=1 the existing DIR is reopened as-is (nothing is written).

use std::path::PathBuf;
use std::time::Instant;

use mrecordlog::{MultiRecordLog, PersistAction, PersistPolicy};

struct Lcg(u64);

impl Lcg {
    fn next(&mut self) -> u64 {
        self.0 = self
            .0
            .wrapping_mul(6364136223846793005)
            .wrapping_add(1442695040888963407);
        self.0 >> 33
    }
}

fn arg<T: std::str::FromStr>(args: &[String], idx: usize, default: T) -> T {
    args.get(idx)
        .and_then(|s| s.parse().ok())
        .unwrap_or(default)
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let dir: PathBuf = args
        .get(1)
        .map(PathBuf::from)
        .unwrap_or_else(|| std::env::temp_dir().join("mrecordlog-replay-backlog"));
    let num_queues: usize = arg(&args, 2, 6);
    let num_appends: usize = arg(&args, 3, 200_000);
    let lag: u64 = arg(&args, 4, 25_000);
    let payload_len: usize = arg(&args, 5, 64);

    let reopen_only = std::env::var("REOPEN_ONLY").map(|v| v == "1").unwrap_or(false);

    let queues: Vec<String> = (0..num_queues).map(|i| format!("source-{i:02}")).collect();
    let mut rng = Lcg(42);
    let write_start = Instant::now();
    if !reopen_only {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let mut log =
            MultiRecordLog::open_with_prefs(&dir, PersistPolicy::Always(PersistAction::Flush))
                .unwrap();
        for queue in &queues {
            log.create_queue(queue).unwrap();
        }
        let mut payload = vec![0u8; payload_len];
        for i in 0..num_appends {
            let queue = &queues[(rng.next() as usize) % num_queues];
            for (j, b) in payload.iter_mut().enumerate() {
                *b = (i as u8).wrapping_add(j as u8);
            }
            let outcome = log.append_record(queue, None, &payload[..]).unwrap();
            let last = outcome.last_position.unwrap();
            if last >= lag {
                log.truncate(queue, ..=last - lag).unwrap();
            }
        }
        // process stops here: no clean shutdown
    }
    let write_elapsed = write_start.elapsed();

    let reopen_start = Instant::now();
    let log = MultiRecordLog::open(&dir).unwrap();
    let reopen_elapsed = reopen_start.elapsed();

    let mut total = 0usize;
    for queue in &queues {
        let mut count = 0usize;
        let mut first = None;
        let mut last = None;
        for record in log.range(queue, ..).unwrap() {
            if first.is_none() {
                first = Some(record.position);
            }
            last = Some(record.position);
            count += 1;
        }
        total += count;
        println!("{queue}: records={count} first={first:?} last={last:?}");
    }
    println!(
        "queues={} appends={} kept={} write_ms={} reopen_ms={}",
        num_queues,
        num_appends,
        total,
        write_elapsed.as_millis(),
        reopen_elapsed.as_millis()
    );
}
