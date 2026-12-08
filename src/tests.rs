use std::borrow::Cow;

use bytes::Buf;

use crate::{MultiRecordLog, Record};

fn read_all_records<'a>(multi_record_log: &'a MultiRecordLog, queue: &str) -> Vec<Cow<'a, [u8]>> {
    let mut records = Vec::new();
    let mut next_pos = u64::default();
    for Record { position, payload } in multi_record_log.range(queue, next_pos..).unwrap() {
        assert_eq!(position, next_pos);
        records.push(payload);
        next_pos += 1;
    }
    records
}

#[test]
fn test_multi_record_log_new() {
    let tempdir = tempfile::tempdir().unwrap();
    MultiRecordLog::open(tempdir.path()).unwrap();
}

#[test]
fn test_multi_record_log_create_queue() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue").unwrap();
        assert!(&multi_record_log.queue_exists("queue"));
    }
}

#[test]
fn test_multi_record_log_create_queue_after_reopen() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue").unwrap();
    }
    {
        let multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        assert!(&multi_record_log.queue_exists("queue"));
    }
}

#[test]
fn test_multi_record_log_simple() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue").unwrap();
        multi_record_log
            .append_record("queue", None, &b"hello"[..])
            .unwrap();
        multi_record_log
            .append_record("queue", None, &b"happy"[..])
            .unwrap();
        assert_eq!(
            &read_all_records(&multi_record_log, "queue"),
            &[b"hello".as_slice(), b"happy".as_slice()]
        );
        assert_eq!(&multi_record_log.list_file_numbers(), &[0]);
    }
}

#[test]
fn test_multi_record_log_chained() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue").unwrap();
        multi_record_log
            .append_record(
                "queue",
                None,
                b"world".chain(&b" "[..]).chain(&b"order"[..]),
            )
            .unwrap();
        multi_record_log
            .append_record(
                "queue",
                None,
                b"nice"[..].chain(&b" "[..]).chain(&b"day"[..]),
            )
            .unwrap();
        assert_eq!(
            &read_all_records(&multi_record_log, "queue"),
            &[b"world order".as_slice(), b"nice day".as_slice()]
        );
        assert_eq!(&multi_record_log.list_file_numbers(), &[0]);
    }
}

#[test]
fn test_multi_record_log_reopen() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue").unwrap();
        multi_record_log
            .append_record("queue", None, &b"hello"[..])
            .unwrap();
        multi_record_log
            .append_record("queue", None, &b"happy"[..])
            .unwrap();
    }
    {
        let multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        assert_eq!(
            &read_all_records(&multi_record_log, "queue"),
            &[b"hello".as_slice(), b"happy".as_slice()]
        );
        assert_eq!(&multi_record_log.list_file_numbers(), &[0]);
    }
}

#[test]
fn test_multi_record_log() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue1").unwrap();
        multi_record_log.create_queue("queue2").unwrap();
        multi_record_log
            .append_record("queue1", None, &b"hello"[..])
            .unwrap();
        multi_record_log
            .append_record("queue2", None, &b"maitre"[..])
            .unwrap();
        multi_record_log
            .append_record("queue1", None, &b"happy"[..])
            .unwrap();
        multi_record_log
            .append_record("queue1", None, &b"tax"[..])
            .unwrap();
        multi_record_log
            .append_record("queue2", None, &b"corbeau"[..])
            .unwrap();
        assert_eq!(
            &read_all_records(&multi_record_log, "queue1"),
            &[b"hello".as_slice(), b"happy".as_slice(), b"tax".as_slice()]
        );
        assert_eq!(
            &read_all_records(&multi_record_log, "queue2"),
            &[b"maitre".as_slice(), b"corbeau".as_slice()]
        );
        assert_eq!(&multi_record_log.list_file_numbers(), &[0]);
    }
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log
            .append_record("queue1", None, &b"bubu"[..])
            .unwrap();
        assert_eq!(
            &read_all_records(&multi_record_log, "queue1"),
            &[
                b"hello".as_slice(),
                b"happy".as_slice(),
                b"tax".as_slice(),
                b"bubu".as_slice()
            ]
        );
        assert_eq!(&multi_record_log.list_file_numbers(), &[0]);
    }
}

#[test]
fn test_multi_record_position_known_after_truncate() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue").unwrap();
        assert_eq!(
            multi_record_log
                .append_record("queue", None, &b"1"[..])
                .unwrap()
                .last_position,
            Some(0)
        );
    }
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        assert_eq!(
            multi_record_log
                .append_record("queue", None, &b"2"[..])
                .unwrap()
                .last_position,
            Some(1)
        );
        assert_eq!(&multi_record_log.list_file_numbers(), &[0]);
    }
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.truncate("queue", ..=1).unwrap();
        assert_eq!(&multi_record_log.list_file_numbers(), &[0]);
    }
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        assert_eq!(
            multi_record_log
                .append_record("queue", None, &b"hello"[..])
                .unwrap()
                .last_position,
            Some(2)
        );
    }
}

#[test]
fn test_multi_insert_truncate() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue").unwrap();
        assert_eq!(
            multi_record_log
                .append_records(
                    "queue",
                    None,
                    [b"1", b"2", b"3", b"4"].into_iter().map(|r| r.as_slice())
                )
                .unwrap()
                .last_position,
            Some(3)
        );
        assert_eq!(
            &read_all_records(&multi_record_log, "queue"),
            &[
                b"1".as_slice(),
                b"2".as_slice(),
                b"3".as_slice(),
                b"4".as_slice()
            ]
        );

        multi_record_log.truncate("queue", ..=0).unwrap();
        assert_eq!(
            &multi_record_log
                .range("queue", ..)
                .unwrap()
                .map(|record| record.payload)
                .collect::<Vec<_>>(),
            &[b"2".as_slice(), b"3".as_slice(), b"4".as_slice()]
        )
    }
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.truncate("queue", ..=1).unwrap();

        assert_eq!(
            &multi_record_log
                .range("queue", ..)
                .unwrap()
                .map(|record| record.payload)
                .collect::<Vec<_>>(),
            &[b"3".as_slice(), b"4".as_slice()]
        )
    }
    {
        let multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        assert_eq!(
            &multi_record_log
                .range("queue", ..)
                .unwrap()
                .map(|record| record.payload)
                .collect::<Vec<_>>(),
            &[b"3".as_slice(), b"4".as_slice()]
        )
    }
}

#[test]
fn test_truncate_range_correct_pos() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue").unwrap();
        assert_eq!(
            multi_record_log
                .append_record("queue", None, &b"1"[..])
                .unwrap()
                .last_position,
            Some(0)
        );
        assert_eq!(
            multi_record_log
                .append_record("queue", None, &b"2"[..])
                .unwrap()
                .last_position,
            Some(1)
        );
        multi_record_log.truncate("queue", ..=1).unwrap();
        assert_eq!(
            multi_record_log
                .append_record("queue", None, &b"3"[..])
                .unwrap()
                .last_position,
            Some(2)
        );
        assert_eq!(
            multi_record_log
                .range("queue", ..)
                .unwrap()
                .collect::<Vec<_>>(),
            &[Record::new(2u64, b"3")]
        );

        assert_eq!(
            multi_record_log
                .range("queue", 2..)
                .unwrap()
                .collect::<Vec<_>>(),
            &[Record::new(2, b"3")]
        );

        use std::ops::Bound;
        assert_eq!(
            multi_record_log
                .range("queue", (Bound::Excluded(1), Bound::Unbounded))
                .unwrap()
                .collect::<Vec<_>>(),
            &[Record::new(2, b"3")]
        );
    }
}

#[test]
fn test_multi_record_size() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        assert_eq!(multi_record_log.resource_usage().memory_used_bytes, 0);
        assert_eq!(multi_record_log.resource_usage().memory_allocated_bytes, 0);

        multi_record_log.create_queue("queue").unwrap();
        let size_mem_create = multi_record_log.resource_usage();
        assert!(size_mem_create.memory_used_bytes > 0);
        assert!(size_mem_create.memory_allocated_bytes >= size_mem_create.memory_used_bytes);

        multi_record_log
            .append_record("queue", None, &b"hello"[..])
            .unwrap();
        let size_mem_append = multi_record_log.resource_usage();
        assert!(size_mem_append.memory_used_bytes > size_mem_create.memory_used_bytes);
        assert!(size_mem_append.memory_allocated_bytes >= size_mem_append.memory_used_bytes);
        assert!(size_mem_append.memory_allocated_bytes >= size_mem_create.memory_allocated_bytes);

        multi_record_log.truncate("queue", ..=0).unwrap();
        let size_mem_truncate = multi_record_log.resource_usage();
        assert!(size_mem_truncate.memory_used_bytes < size_mem_append.memory_used_bytes);
    }
}

#[test]
fn test_open_corrupted() {
    // a single frame is 32k. We write more than 2 frames worth of data, corrupt one,
    // and verify we still read more than half the records successfully.
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue").unwrap();

        // 8192 * 8bytes = 64k without overhead.
        for i in 0..8192 {
            multi_record_log
                .append_record("queue", Some(i), format!("{i:08}").as_bytes())
                .unwrap();
        }
    }
    {
        use std::fs::OpenOptions;
        use std::io::*;
        // corrupt the file
        let file = std::fs::read_dir(tempdir.path())
            .unwrap()
            .filter_map(Result::ok)
            .find(|file| !file.file_name().to_str().unwrap().starts_with('.'))
            .unwrap();

        let mut file = OpenOptions::new().write(true).open(file.path()).unwrap();
        // jump somewhere in the middle
        file.seek(SeekFrom::Start(10240)).unwrap();
        file.write_all(b"this will corrupt the file. Good :-)")
            .unwrap();
    }
    {
        let multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();

        let mut count = 0;
        for Record { position, payload } in multi_record_log.range("queue", ..).unwrap() {
            assert_eq!(payload, format!("{position:08}").as_bytes());
            count += 1;
        }
        assert!(count > 4096);
    }
}

#[test]
fn test_create_twice() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        multi_record_log.create_queue("queue1").unwrap();
        multi_record_log
            .append_record("queue1", None, &b"hello"[..])
            .unwrap();
        multi_record_log.create_queue("queue1").unwrap_err();
        assert_eq!(multi_record_log.range("queue1", ..).unwrap().count(), 1);
    }
    {
        let multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
        assert_eq!(multi_record_log.range("queue1", ..).unwrap().count(), 1);
    }
}

#[test]
fn test_last_position() {
    let tempdir = tempfile::tempdir().unwrap();

    let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
    multi_record_log.last_position("queue1").unwrap_err();

    multi_record_log.create_queue("queue1").unwrap();
    let last_pos = multi_record_log.last_position("queue1").unwrap();
    assert!(last_pos.is_none());

    multi_record_log
        .append_record("queue1", None, &b"hello"[..])
        .unwrap();

    let last_pos = multi_record_log.last_position("queue1").unwrap().unwrap();
    assert_eq!(last_pos, 0);

    multi_record_log.truncate("queue1", ..=0).unwrap();

    let last_pos = multi_record_log.last_position("queue1").unwrap().unwrap();
    assert_eq!(last_pos, 0);
}

#[test]
fn test_last_record() {
    let tempdir = tempfile::tempdir().unwrap();

    let mut multi_record_log = MultiRecordLog::open(tempdir.path()).unwrap();
    multi_record_log.last_position("queue1").unwrap_err();

    multi_record_log.create_queue("queue1").unwrap();
    let last_record = multi_record_log.last_position("queue1").unwrap();
    assert!(last_record.is_none());

    multi_record_log
        .append_record("queue1", None, &b"hello"[..])
        .unwrap();

    let Record { position, payload } = multi_record_log.last_record("queue1").unwrap().unwrap();
    assert_eq!(position, 0);
    assert_eq!(payload, &b"hello"[..]);

    multi_record_log.truncate("queue1", ..=0).unwrap();

    let last_record = multi_record_log.last_record("queue1").unwrap();
    assert!(last_record.is_none());
}

fn wal_file_paths(dir: &std::path::Path) -> Vec<std::path::PathBuf> {
    let mut paths: Vec<std::path::PathBuf> = std::fs::read_dir(dir)
        .unwrap()
        .filter_map(Result::ok)
        .map(|entry| entry.path())
        .filter(|path| {
            path.file_name()
                .and_then(|name| name.to_str())
                .map(|name| name.starts_with("wal-"))
                .unwrap_or(false)
        })
        .collect();
    paths.sort();
    paths
}

fn assert_records_well_formed(log: &MultiRecordLog, queue: &str) {
    for Record { position, payload } in log.range(queue, ..).unwrap() {
        assert_eq!(payload, format!("{position:08}").as_bytes());
    }
}

fn snapshot(log: &MultiRecordLog, queue: &str) -> Vec<(u64, Vec<u8>)> {
    log.range(queue, ..)
        .unwrap()
        .map(|record| (record.position, record.payload.to_vec()))
        .collect()
}

// Regression test for the power-cut "lost pages" scenario: a range of pages in a WAL
// file reads back as zeros while valid frames survive after it. Recovery must trim the
// stale tail so that appends made after the first reopen are still exactly there after
// the next reopen, with nothing resurrected or lost.
#[test]
fn test_zero_hole_with_valid_frames_after_it() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut log = MultiRecordLog::open(tempdir.path()).unwrap();
        log.create_queue("queue").unwrap();
        // Append until the log physically spans several WAL files.
        let mut i = 0u64;
        while log.list_file_numbers().len() < 3 {
            log.append_record("queue", Some(i), format!("{i:08}").as_bytes())
                .unwrap();
            i += 1;
        }
    }
    let mut files = wal_file_paths(tempdir.path());
    assert!(files.len() >= 3, "the log should span several WAL files");

    // Zero the tail of the *first* (full) file. The frame reader then stops inside it
    // on an all-zero header, so every later WAL file holds data replay cannot reach and
    // becomes stale and must be discarded.
    let first_file = files.remove(0);
    let file_len = std::fs::metadata(&first_file).unwrap().len() as usize;
    let hole_start = file_len - 40_000;
    {
        use std::io::{Seek, SeekFrom, Write};
        let mut file = std::fs::OpenOptions::new()
            .write(true)
            .open(&first_file)
            .unwrap();
        file.seek(SeekFrom::Start(hole_start as u64)).unwrap();
        file.write_all(&vec![0u8; file_len - hole_start]).unwrap();
    }

    // First reopen after the damage: recovers the prefix before the hole and trims
    // everything replay did not reach, including the later WAL files.
    let recovered = {
        let log = MultiRecordLog::open(tempdir.path()).unwrap();
        assert_records_well_formed(&log, "queue");
        snapshot(&log, "queue")
    };
    // The later files held data replay could not reach, so they must be gone, and the
    // first file must have been re-extended to its nominal full size.
    let remaining = wal_file_paths(tempdir.path());
    assert_eq!(remaining.len(), 1);
    assert_eq!(
        std::fs::metadata(&remaining[0]).unwrap().len(),
        file_len as u64
    );

    // Keep ingesting after the damaged reopen; these operations return success and so
    // must survive the next reopen.
    let acknowledged = {
        let mut log = MultiRecordLog::open(tempdir.path()).unwrap();
        let next = log
            .last_position("queue")
            .unwrap()
            .map(|position| position + 1)
            .unwrap_or(0);
        let mut state = recovered;
        for j in 0..500u64 {
            let position = next + j;
            log.append_record("queue", Some(position), format!("{position:08}").as_bytes())
                .unwrap();
            state.push((position, format!("{position:08}").as_bytes().to_vec()));
        }
        state
    };

    // Second reopen must report exactly the acknowledged state.
    let log = MultiRecordLog::open(tempdir.path()).unwrap();
    assert_eq!(snapshot(&log, "queue"), acknowledged);
    assert_records_well_formed(&log, "queue");
}

// A WAL file physically shorter than one block (a torn last write, or a crash in the
// middle of recovery's truncate/re-extend) must open successfully and reopen stably.
#[test]
fn test_reopen_after_sub_block_truncation() {
    let tempdir = tempfile::tempdir().unwrap();
    {
        let mut log = MultiRecordLog::open(tempdir.path()).unwrap();
        log.create_queue("queue").unwrap();
        for i in 0..100u64 {
            log.append_record("queue", Some(i), format!("{i:08}").as_bytes())
                .unwrap();
        }
    }
    let wal_file = wal_file_paths(tempdir.path()).pop().unwrap();
    std::fs::OpenOptions::new()
        .write(true)
        .open(&wal_file)
        .unwrap()
        .set_len(50)
        .unwrap();

    let first = MultiRecordLog::open(tempdir.path()).unwrap();
    let first_state = snapshot(&first, "queue");
    // Recovery re-extends the file to its nominal size, so a second open is identical.
    let second = MultiRecordLog::open(tempdir.path()).unwrap();
    assert_eq!(snapshot(&second, "queue"), first_state);
}

// Across many clean crash cycles, every successful append/truncate/delete/create must
// be reflected exactly after reopen, repeatedly.
#[test]
fn test_repeated_reopen_cycles_preserve_state() {
    let tempdir = tempfile::tempdir().unwrap();
    let mut log = MultiRecordLog::open(tempdir.path()).unwrap();
    log.create_queue("queue").unwrap();

    let mut model: Vec<(u64, Vec<u8>)> = Vec::new();
    let mut next_position = 0u64;
    for cycle in 0..8u64 {
        for _ in 0..200 {
            let payload = format!("{next_position:08}");
            log.append_record("queue", Some(next_position), payload.as_bytes())
                .unwrap();
            model.push((next_position, payload.into_bytes()));
            next_position += 1;
        }
        // Drop the first quarter of the retained records every other cycle.
        if cycle % 2 == 1 {
            if let Some((cut, _)) = model.get(model.len() / 4) {
                let cut = *cut;
                log.truncate("queue", ..=cut.saturating_sub(1)).unwrap();
                model.retain(|(position, _)| *position >= cut);
            }
        }
        // Periodically delete and recreate the queue.
        if cycle == 4 {
            log.delete_queue("queue").unwrap();
            log.create_queue("queue").unwrap();
            model.clear();
        }
        drop(log);
        log = MultiRecordLog::open(tempdir.path()).unwrap();
        assert_eq!(snapshot(&log, "queue"), model);
    }
}
