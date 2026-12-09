//! Simulates the field setup: a device database opened with a 4 MiB page cache, a backup job that
//! keeps a persistent savepoint, and a power cut. Everything that reached the "disk" before the
//! last fsync survives; nothing after it does. The database is then reopened from that image and
//! the bytes the open pulls from storage are counted.
//!
//! cargo run --release --manifest-path repro/Cargo.toml -- [rows] [--no-savepoint] [--cache-mib N]

use redb::{
    BackendError, Database, ReadableDatabase, ReadableTableMetadata, StorageBackend,
    TableDefinition,
};
use std::fs::OpenOptions;
use std::os::unix::fs::FileExt;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};

const EVENTS: TableDefinition<u64, &[u8]> = TableDefinition::new("events");

#[derive(Debug, Default)]
struct PowerCutDisk {
    cache: Mutex<Vec<u8>>,
    platter: Arc<Mutex<Vec<u8>>>,
}

impl StorageBackend for PowerCutDisk {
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
        Ok(())
    }
    fn sync_data(&self) -> Result<(), BackendError> {
        *self.platter.lock().unwrap() = self.cache.lock().unwrap().clone();
        Ok(())
    }
    fn write(&self, offset: u64, data: &[u8]) -> Result<(), BackendError> {
        let mut c = self.cache.lock().unwrap();
        let o = offset as usize;
        c[o..o + data.len()].copy_from_slice(data);
        Ok(())
    }
}

#[derive(Debug)]
struct MeteredFile {
    file: std::fs::File,
    read_bytes: Arc<AtomicU64>,
}

impl StorageBackend for MeteredFile {
    fn len(&self) -> Result<u64, BackendError> {
        Ok(self.file.metadata()?.len())
    }
    fn read(&self, offset: u64, out: &mut [u8]) -> Result<(), BackendError> {
        self.file.read_exact_at(out, offset)?;
        self.read_bytes.fetch_add(out.len() as u64, Ordering::Relaxed);
        Ok(())
    }
    fn set_len(&self, len: u64) -> Result<(), BackendError> {
        self.file.set_len(len)?;
        Ok(())
    }
    fn sync_data(&self) -> Result<(), BackendError> {
        self.file.sync_data()?;
        Ok(())
    }
    fn write(&self, offset: u64, data: &[u8]) -> Result<(), BackendError> {
        self.file.write_all_at(data, offset)?;
        Ok(())
    }
}

fn mib(x: u64) -> f64 {
    x as f64 / (1024.0 * 1024.0)
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut rows: u64 = 60_000;
    let mut savepoint = true;
    let mut cache_mib: usize = 4;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--no-savepoint" => savepoint = false,
            "--cache-mib" => {
                i += 1;
                cache_mib = args[i].parse().unwrap();
            }
            n => rows = n.parse().expect("rows"),
        }
        i += 1;
    }

    // 1. normal operation: append-mostly event log, 30 batches, backup savepoint near the end
    let platter = Arc::new(Mutex::new(Vec::new()));
    let disk = PowerCutDisk { cache: Mutex::new(Vec::new()), platter: platter.clone() };
    let db = Database::builder().create_with_backend(disk).unwrap();
    let batches = 30u64;
    let mut next = 0u64;
    let mut x = 0x2545F4914F6CDD1Du64;
    for b in 0..batches {
        let tx = db.begin_write().unwrap();
        if savepoint && b == batches - 2 {
            tx.persistent_savepoint().unwrap();
        }
        {
            let mut t = tx.open_table(EVENTS).unwrap();
            for _ in 0..rows / batches {
                x ^= x << 13;
                x ^= x >> 7;
                x ^= x << 17;
                let k = if x % 10 == 0 && next > 0 { x % next } else { next += 1; next - 1 };
                let v = vec![(x >> 8) as u8; 60 + (x % 240) as usize];
                t.insert(k, v.as_slice()).unwrap();
            }
        }
        tx.commit().unwrap();
    }
    // 2. power cut: the process dies without closing the database
    std::mem::forget(db);
    let image = platter.lock().unwrap().clone();

    let dir = std::env::temp_dir().join(format!("redb-power-loss-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("device.redb");
    std::fs::write(&path, &image).unwrap();

    // 3. next boot: open with the device's cache size and count what the open reads
    let read_bytes = Arc::new(AtomicU64::new(0));
    let file = OpenOptions::new().read(true).write(true).open(&path).unwrap();
    let backend = MeteredFile { file, read_bytes: read_bytes.clone() };
    let started = std::time::Instant::now();
    let db = Database::builder()
        .set_cache_size(cache_mib * 1024 * 1024)
        .create_with_backend(backend)
        .unwrap();
    let elapsed = started.elapsed();
    let recovered = read_bytes.load(Ordering::Relaxed);

    let len = db.begin_read().unwrap().open_table(EVENTS).unwrap().len().unwrap();
    let stats = db.begin_write().unwrap().stats().unwrap();
    let in_use = stats.allocated_pages() * stats.page_size() as u64;
    println!("rows after recovery     : {len}");
    println!("file size               : {:.1} MiB", mib(image.len() as u64));
    println!("pages in use            : {:.1} MiB", mib(in_use));
    println!("page cache              : {cache_mib} MiB");
    println!("persistent savepoint    : {}", if savepoint { "yes" } else { "no" });
    println!(
        "read during recovery    : {:.1} MiB ({:.2}x the pages in use), {:.0} ms",
        mib(recovered),
        recovered as f64 / in_use as f64,
        elapsed.as_secs_f64() * 1e3
    );
    drop(db);
    let _ = std::fs::remove_dir_all(&dir);
}
