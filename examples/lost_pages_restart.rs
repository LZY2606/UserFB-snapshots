//! Replays what we saw on an ingest node after a power cut: the last part of the active
//! WAL file came back from disk with a range of pages missing (read back as zeros) while
//! later pages were there. The node restarted fine, kept ingesting, and the restart after
//! that went wrong.
//!
//! Usage: cargo run --release --example lost_pages_restart -- [DIR]

use std::fs::OpenOptions;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

use mrecordlog::MultiRecordLog;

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

fn ingest(log: &mut MultiRecordLog, seed: u64, ops: usize) {
    let mut rng = Lcg(seed);
    let queues: Vec<String> = log.list_queues().map(str::to_string).collect();
    for _ in 0..ops {
        let queue = &queues[(rng.next() % queues.len() as u64) as usize];
        if rng.next() % 4 == 0 {
            if let Some(last) = log.last_position(queue).unwrap() {
                log.truncate(queue, ..=last.saturating_sub(rng.next() % 40))
                    .unwrap();
            }
        } else {
            let len = if rng.next() % 50 == 0 { 40_000 } else { 200 };
            let payload = vec![(rng.next() & 0xff) as u8; len];
            log.append_record(queue, None, &payload[..]).unwrap();
        }
    }
}

fn describe(log: &MultiRecordLog) -> String {
    let mut queues: Vec<&str> = log.list_queues().collect();
    queues.sort();
    queues
        .iter()
        .map(|q| {
            let n = log.range(q, ..).unwrap().count();
            format!("{q}: {n} records, last={:?}", log.last_position(q).unwrap())
        })
        .collect::<Vec<_>>()
        .join("\n")
}

fn drop_pages(dir: &Path) {
    let path = dir.join("wal-00000000000000000000");
    let mut file = OpenOptions::new().read(true).write(true).open(path).unwrap();
    let mut data = Vec::new();
    file.read_to_end(&mut data).unwrap();
    let end = data.iter().rposition(|b| *b != 0).map(|p| p + 1).unwrap_or(0);
    let start = end.saturating_sub(200_000);
    file.seek(SeekFrom::Start(start as u64)).unwrap();
    file.write_all(&vec![0u8; 40_000]).unwrap();
}

fn main() {
    let dir: PathBuf = std::env::args()
        .nth(1)
        .map(PathBuf::from)
        .unwrap_or_else(|| std::env::temp_dir().join("mrecordlog-lost-pages"));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    {
        let mut log = MultiRecordLog::open(&dir).unwrap();
        for i in 0..5 {
            log.create_queue(&format!("tenant-{i}")).unwrap();
        }
        ingest(&mut log, 1, 3000);
    }
    drop_pages(&dir);

    let acked = {
        let mut log = MultiRecordLog::open(&dir).unwrap();
        println!("-- first restart --\n{}", describe(&log));
        ingest(&mut log, 99, 120);
        describe(&log)
    };
    println!("-- acknowledged before second restart --\n{acked}");
    match MultiRecordLog::open(&dir) {
        Ok(log) => {
            let now = describe(&log);
            println!("-- second restart --\n{now}");
            println!("{}", if now == acked { "OK" } else { "MISMATCH" });
        }
        Err(err) => println!("-- second restart --\nopen failed: {err:?}"),
    }
}
