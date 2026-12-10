//! Crash-recovery stress test for the fused verify-and-rebuild walk used at open: mixed
//! one/two-phase commits, `Durability::None` commits, a normal and a multimap table, and a
//! persistent savepoint, with power cuts that persist a random subset of the writes not yet
//! synced. After every cut the reopened database must expose exactly the state of the last
//! durable commit, and it must stay usable: more writes, a clean close and reopen,
//! `check_integrity()`, and a restore to the persistent savepoint.

use redb::{
    BackendError, Database, Durability, MultimapTableDefinition, ReadableDatabase,
    ReadableMultimapTable, ReadableTable, ReadableTableMetadata, StorageBackend, TableDefinition,
};
use std::collections::BTreeMap;
use std::sync::{Arc, Mutex};

const T: TableDefinition<u64, &[u8]> = TableDefinition::new("t");
const MM: MultimapTableDefinition<u64, u64> = MultimapTableDefinition::new("mm");

#[derive(Debug)]
enum Op {
    Write(u64, Vec<u8>),
    SetLen(u64),
}

// A disk with a volatile write cache: reads and writes go to `cache`, and only sync_data()
// makes the contents durable in `platter`. The writes since the last sync are recorded, so a
// simulated power cut can persist any subset of them.
#[derive(Debug, Default)]
struct CrashDisk {
    cache: Mutex<Vec<u8>>,
    platter: Arc<Mutex<Vec<u8>>>,
    pending: Arc<Mutex<Vec<Op>>>,
}

impl CrashDisk {
    // The image the next boot sees: everything synced, plus a coin-flip subset of the rest
    fn crash_image(&self, mut rng: u64) -> Vec<u8> {
        let mut image = self.platter.lock().unwrap().clone();
        for op in self.pending.lock().unwrap().iter() {
            rng ^= rng << 13;
            rng ^= rng >> 7;
            rng ^= rng << 17;
            if rng % 2 == 0 {
                continue;
            }
            match op {
                Op::Write(offset, data) => {
                    let offset = *offset as usize;
                    if offset + data.len() > image.len() {
                        image.resize(offset + data.len(), 0);
                    }
                    image[offset..offset + data.len()].copy_from_slice(data);
                }
                Op::SetLen(len) => image.resize(*len as usize, 0),
            }
        }
        image
    }
}

impl StorageBackend for CrashDisk {
    fn len(&self) -> Result<u64, BackendError> {
        Ok(self.cache.lock().unwrap().len() as u64)
    }
    fn read(&self, offset: u64, out: &mut [u8]) -> Result<(), BackendError> {
        let c = self.cache.lock().unwrap();
        let o = offset as usize;
        out.copy_from_slice(&c[o..o + out.len()]);
        Ok(())
    }
    fn set_len(&self, len: u64) -> Result<(), BackendError> {
        self.cache.lock().unwrap().resize(len as usize, 0);
        self.pending.lock().unwrap().push(Op::SetLen(len));
        Ok(())
    }
    fn sync_data(&self) -> Result<(), BackendError> {
        *self.platter.lock().unwrap() = self.cache.lock().unwrap().clone();
        self.pending.lock().unwrap().clear();
        Ok(())
    }
    fn write(&self, offset: u64, data: &[u8]) -> Result<(), BackendError> {
        let mut c = self.cache.lock().unwrap();
        let o = offset as usize;
        if o + data.len() > c.len() {
            c.resize(o + data.len(), 0);
        }
        c[o..o + data.len()].copy_from_slice(data);
        self.pending
            .lock()
            .unwrap()
            .push(Op::Write(offset, data.to_vec()));
        Ok(())
    }
}

#[derive(Clone, Debug, Default, PartialEq)]
struct Contents {
    table: BTreeMap<u64, Vec<u8>>,
    multimap: BTreeMap<u64, Vec<u64>>,
}

fn row_bytes(k: u64, fill: u64) -> Vec<u8> {
    let len = 40 + (k % 200) as usize;
    let mut v = vec![0u8; len];
    for (i, b) in v.iter_mut().enumerate() {
        *b = (k.wrapping_mul(0x9E37_79B9) ^ fill ^ i as u64) as u8;
    }
    v
}

fn check_contents(db: &Database, expected: &Contents) {
    let txn = db.begin_read().unwrap();
    let t = txn.open_table(T).unwrap();
    assert_eq!(t.len().unwrap(), expected.table.len() as u64);
    for (k, v) in &expected.table {
        assert_eq!(t.get(k).unwrap().unwrap().value(), *v, "table key {k}");
    }
    let mm = txn.open_multimap_table(MM).unwrap();
    for (k, vs) in &expected.multimap {
        let got: Vec<u64> = mm.get(k).unwrap().map(|r| r.unwrap().value()).collect();
        let mut sorted = vs.clone();
        sorted.sort_unstable();
        assert_eq!(&got, &sorted, "multimap key {k}");
    }
}

// Runs the workload on a fresh disk and returns the disk, the savepoint id, the state of the
// last durable commit, and the state captured by the persistent savepoint.
fn run_workload(seed: u64) -> (CrashDisk, u64, Contents, Contents) {
    let disk = CrashDisk::default();
    let db = Database::builder()
        .set_cache_size(4 * 1024 * 1024)
        .create_with_backend(CrashDisk {
            cache: Mutex::new(disk.cache.lock().unwrap().clone()),
            platter: disk.platter.clone(),
            pending: disk.pending.clone(),
        })
        .unwrap();

    let mut state = Contents::default();
    let savepoint_state;
    let durable_state;

    // t1: baseline, two-phase commit
    let mut txn = db.begin_write().unwrap();
    txn.set_two_phase_commit(true);
    {
        let mut t = txn.open_table(T).unwrap();
        for k in 0..800u64 {
            t.insert(k, row_bytes(k, seed).as_slice()).unwrap();
            state.table.insert(k, row_bytes(k, seed));
        }
        let mut mm = txn.open_multimap_table(MM).unwrap();
        for k in 0..200u64 {
            for j in 0..(k % 3 + 1) {
                mm.insert(k, j ^ seed).unwrap();
                state.multimap.entry(k).or_default().push(j ^ seed);
            }
        }
    }
    txn.commit().unwrap();

    // t2: one-phase commit, deletes and updates
    let txn = db.begin_write().unwrap();
    {
        let mut t = txn.open_table(T).unwrap();
        for k in 0..800u64 {
            if k % 7 == 0 {
                t.remove(k).unwrap();
                state.table.remove(&k);
            } else if k % 5 == 0 {
                let v = row_bytes(k, seed + 1);
                t.insert(k, v.as_slice()).unwrap();
                state.table.insert(k, v);
            }
        }
    }
    txn.commit().unwrap();

    // t3: the backup job's persistent savepoint, then more writes in the same transaction
    let txn = db.begin_write().unwrap();
    let savepoint_id = txn.persistent_savepoint().unwrap();
    savepoint_state = state.clone();
    {
        let mut t = txn.open_table(T).unwrap();
        for k in 1000..1400u64 {
            t.insert(k, row_bytes(k, seed + 2).as_slice()).unwrap();
            state.table.insert(k, row_bytes(k, seed + 2));
        }
        let mut mm = txn.open_multimap_table(MM).unwrap();
        for k in 0..200u64 {
            if k % 2 == 0 {
                mm.remove_all(k).unwrap();
                state.multimap.remove(&k);
            }
        }
    }
    txn.commit().unwrap();

    // t4: non-durable commit; folded into the next durable commit
    let mut txn = db.begin_write().unwrap();
    txn.set_durability(Durability::None).unwrap();
    {
        let mut t = txn.open_table(T).unwrap();
        for k in 2000..2200u64 {
            t.insert(k, row_bytes(k, seed + 3).as_slice()).unwrap();
            state.table.insert(k, row_bytes(k, seed + 3));
        }
    }
    txn.commit().unwrap();

    // t5: the last durable commit before the power cut
    let mut txn = db.begin_write().unwrap();
    txn.set_two_phase_commit(seed % 2 == 0);
    {
        let mut t = txn.open_table(T).unwrap();
        for k in 3000..3400u64 {
            t.insert(k, row_bytes(k, seed + 4).as_slice()).unwrap();
            state.table.insert(k, row_bytes(k, seed + 4));
        }
        let mut mm = txn.open_multimap_table(MM).unwrap();
        for k in 500..700u64 {
            mm.insert(k, k ^ seed).unwrap();
            state.multimap.entry(k).or_default().push(k ^ seed);
        }
    }
    txn.commit().unwrap();
    durable_state = state.clone();

    // t6: non-durable commit that the power cut must lose
    let mut txn = db.begin_write().unwrap();
    txn.set_durability(Durability::None).unwrap();
    {
        let mut t = txn.open_table(T).unwrap();
        for k in 9000..9200u64 {
            t.insert(k, row_bytes(k, seed + 5).as_slice()).unwrap();
        }
    }
    txn.commit().unwrap();

    // The process dies without closing the database
    std::mem::forget(db);

    (disk, savepoint_id, durable_state, savepoint_state)
}

fn reopen(image: Vec<u8>) -> (Database, Arc<Mutex<Vec<u8>>>) {
    let platter = Arc::new(Mutex::new(image.clone()));
    let backend = CrashDisk {
        cache: Mutex::new(image),
        platter: platter.clone(),
        pending: Arc::new(Mutex::new(vec![])),
    };
    let db = Database::builder()
        .set_cache_size(4 * 1024 * 1024)
        .create_with_backend(backend)
        .unwrap();
    (db, platter)
}

#[test]
fn power_cut_recovers_last_durable_commit() {
    for seed in 0..20u64 {
        let (disk, savepoint_id, durable_state, savepoint_state) = run_workload(seed);
        let image = disk.crash_image(seed.wrapping_mul(0x2545_F491_4F6C_DD1D) | 1);

        // The recovered state must be exactly the last durable commit
        let (db, platter) = reopen(image);
        check_contents(&db, &durable_state);

        // The database keeps working: more writes, a clean close, and a reopen
        let mut expected = durable_state.clone();
        let txn = db.begin_write().unwrap();
        {
            let mut t = txn.open_table(T).unwrap();
            for k in 5000..5100u64 {
                t.insert(k, row_bytes(k, seed + 6).as_slice()).unwrap();
                expected.table.insert(k, row_bytes(k, seed + 6));
            }
        }
        txn.commit().unwrap();
        drop(db);

        let image2 = platter.lock().unwrap().clone();
        let (mut db, _) = reopen(image2);
        check_contents(&db, &expected);
        assert!(db.check_integrity().unwrap(), "seed {seed}");

        // Rolling back to the backup savepoint restores its state
        let mut txn = db.begin_write().unwrap();
        let savepoint = txn.get_persistent_savepoint(savepoint_id).unwrap();
        txn.restore_savepoint(&savepoint).unwrap();
        txn.commit().unwrap();
        check_contents(&db, &savepoint_state);
        drop(db);
    }
}
