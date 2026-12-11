//! Extracts every entry of one or more cabinets the way the upload service
//! does (by name, then sequentially) and prints what came out.
//!
//! cargo run --release --example unpack-audit -- samples/*.cab

use std::io::{self, Cursor, Read};
use std::panic::{self, AssertUnwindSafe};

fn drain<R: Read>(r: &mut R) -> (u64, Option<io::Error>) {
    let mut buf = vec![0u8; 65536];
    let mut n = 0u64;
    loop {
        match r.read(&mut buf) {
            Ok(0) => return (n, None),
            Ok(k) => n += k as u64,
            Err(e) => return (n, Some(e)),
        }
    }
}

fn audit(path: &str) {
    let data = match std::fs::read(path) {
        Ok(d) => d,
        Err(e) => {
            println!("{path}: cannot read: {e}");
            return;
        }
    };
    let input_len = data.len() as u64;
    let mut cabinet = match cab::Cabinet::new(Cursor::new(data)) {
        Ok(c) => c,
        Err(e) => {
            println!("{path}: rejected at open: {e}");
            return;
        }
    };
    let entries: Vec<(String, u32)> = cabinet
        .folder_entries()
        .flat_map(|f| f.file_entries())
        .map(|f| (f.name().to_string(), f.uncompressed_size()))
        .collect();
    println!("{path}: {} entries, {} bytes on disk", entries.len(), input_len);

    let mut delivered = 0u64;
    let mut problems = 0usize;
    for (name, declared) in &entries {
        let outcome = panic::catch_unwind(AssertUnwindSafe(|| {
            match cabinet.read_file(name) {
                Ok(mut r) => drain(&mut r),
                Err(e) => (0, Some(e)),
            }
        }));
        match outcome {
            Ok((n, None)) => {
                delivered += n;
                if n != *declared as u64 {
                    problems += 1;
                }
                if entries.len() <= 12 {
                    println!("  read_file {name:<14} declared {declared:>8}  got {n:>8}");
                }
            }
            Ok((n, Some(e))) => {
                delivered += n;
                problems += 1;
                println!("  read_file {name:<14} error after {n} bytes: {e}");
            }
            Err(_) => {
                problems += 1;
                println!("  read_file {name:<14} PANICKED");
            }
        }
    }

    let outcome = panic::catch_unwind(AssertUnwindSafe(|| {
        let mut seq = Vec::new();
        let mut all = cabinet.all_files();
        while let Some((entry, mut r)) = all.next_file() {
            let (n, err) = drain(&mut r);
            seq.push((entry.name().to_string(), n, err.map(|e| e.to_string())));
        }
        seq
    }));
    match outcome {
        Ok(seq) => {
            println!("  all_files yielded {} of {} entries", seq.len(), entries.len());
            if entries.len() <= 12 {
                for (name, n, err) in seq {
                    match err {
                        None => println!("  all_files {name:<14} got {n:>8}"),
                        Some(e) => println!("  all_files {name:<14} error after {n} bytes: {e}"),
                    }
                }
            }
        }
        Err(_) => println!("  all_files PANICKED"),
    }
    println!(
        "  delivered by name: {} bytes ({:.1}x the cabinet size), entries with problems: {}",
        delivered,
        delivered as f64 / input_len.max(1) as f64,
        problems
    );
}

fn main() {
    panic::set_hook(Box::new(|info| eprintln!("panic: {info}")));
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.is_empty() {
        eprintln!("usage: unpack-audit <file.cab>...");
        std::process::exit(2);
    }
    for path in &args {
        audit(path);
    }
}
