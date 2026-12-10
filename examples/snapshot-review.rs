//! Renders word-level highlights for a regenerated tabular snapshot, the way
//! a snapshot review tool shows them.
//!
//! cargo run --release --example snapshot-review --features inline -- [rows]
//! cargo run --release --example snapshot-review --features inline -- <old> <new>
use std::fs::read_to_string;
use std::time::Instant;

use similar::{ChangeTag, InlineChangeOptions, TextDiff};

fn next(state: &mut u64) -> u64 {
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    *state
}

fn generate(rows: usize) -> (String, String) {
    const STATUS: &[&str] = &["open", "settled", "pending", "void", "held"];
    const WORDS: &[&str] = &[
        "transfer", "fee", "refund", "batch", "card", "wire", "manual", "adjust", "eu", "us",
    ];
    let mut s = 0x5eed_1234_abcd_ef01u64;
    let mut old = String::new();
    let mut new = String::new();
    for row in 0..rows {
        let mut cells_old = vec![format!("txn-{row:06}")];
        let mut cells_new = cells_old.clone();
        for col in 0..12 {
            let cell = match col % 4 {
                0 => format!("{}.{:02}", next(&mut s) % 5000, next(&mut s) % 100),
                1 => STATUS[(next(&mut s) % 5) as usize].to_string(),
                2 => WORDS[(next(&mut s) % 10) as usize].to_string(),
                _ => format!("acct{}", next(&mut s) % 40),
            };
            cells_old.push(cell.clone());
            match next(&mut s) % 10 {
                0 | 1 => {
                    cells_new.push(format!("{}.{:02}", next(&mut s) % 5000, next(&mut s) % 100))
                }
                2 => {}
                _ => cells_new.push(cell),
            }
        }
        cells_old.push(format!("v{}", 1_700_000_000 + row * 7));
        cells_new.push(format!(
            "v{}",
            1_700_086_400 + row * 7 + (next(&mut s) % 5) as usize
        ));
        old.push_str(&cells_old.join(" "));
        old.push('\n');
        new.push_str(&cells_new.join(" "));
        new.push('\n');
    }
    (old, new)
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let (old, new) = match args.as_slice() {
        [old, new] => (read_to_string(old).unwrap(), read_to_string(new).unwrap()),
        [rows] => generate(rows.parse().expect("rows must be a number")),
        [] => generate(6000),
        _ => {
            eprintln!("usage: snapshot-review [rows] | snapshot-review <old> <new>");
            std::process::exit(1);
        }
    };

    let start = Instant::now();
    let diff = TextDiff::from_lines(&old, &new);
    let mut options = InlineChangeOptions::new();
    options.semantic_cleanup(true);

    let mut removed = 0usize;
    let mut added = 0usize;
    let mut emphasized = 0usize;
    let mut checksum = 0xcbf2_9ce4_8422_2325u64;
    for change in diff.iter_all_inline_changes_with_options(options) {
        match change.tag() {
            ChangeTag::Delete => removed += 1,
            ChangeTag::Insert => added += 1,
            ChangeTag::Equal => {}
        }
        for (emph, value) in change.values() {
            if *emph {
                emphasized += value.len();
            }
            for b in value.bytes().chain([*emph as u8]) {
                checksum = (checksum ^ b as u64).wrapping_mul(0x100_0000_01b3);
            }
        }
    }
    let elapsed = start.elapsed();
    println!(
        "lines={} removed={removed} added={added} emphasized_bytes={emphasized} checksum={checksum:016x}",
        old.lines().count()
    );
    println!("render_ms={:.1}", elapsed.as_secs_f64() * 1000.0);
}
