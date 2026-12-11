//! Debug helper for the randomized differential test harness
//! (ref/differential_check.py). Reads one test case per stdin line,
//! tab-separated as:
//!
//!     <mode: i64|f64>\t<confidence>\t<comma separated xs>\t<comma separated ys>
//!
//! and writes one tab-separated result line per case:
//!
//!     <statistic>\t<reject probability>\t<critical value>\t<is rejected 0|1>
//!
//! A single process therefore serves arbitrarily many cases without process
//! spawn overhead. Not part of the public API.
extern crate kolmogorov_smirnov as ks;

use std::io::{self, BufRead};

fn main() {
    let stdin = io::stdin();
    let stdout = io::stdout();
    let mut out = io::BufWriter::new(stdout.lock());

    for line in stdin.lock().lines() {
        let line = line.unwrap();
        if line.is_empty() {
            continue;
        }
        let fields: Vec<&str> = line.split('\t').collect();
        let mode = fields[0];
        let confidence: f64 = fields[1].parse().unwrap();

        match mode {
            "i64" => {
                let xs: Vec<i64> = fields[2]
                    .split(',').filter(|s| !s.is_empty())
                    .map(|s| s.parse().unwrap()).collect();
                let ys: Vec<i64> = fields[3]
                    .split(',').filter(|s| !s.is_empty())
                    .map(|s| s.parse().unwrap()).collect();
                let result = ks::test(&xs, &ys, confidence);
                write_result(&mut out, &result);
            }
            "f64" => {
                let xs: Vec<f64> = fields[2]
                    .split(',').filter(|s| !s.is_empty())
                    .map(|s| s.parse().unwrap()).collect();
                let ys: Vec<f64> = fields[3]
                    .split(',').filter(|s| !s.is_empty())
                    .map(|s| s.parse().unwrap()).collect();
                let result = ks::test_f64(&xs, &ys, confidence);
                write_result(&mut out, &result);
            }
            other => panic!("unknown mode {}", other),
        }
    }
}

fn write_result<W: io::Write>(w: &mut W, result: &ks::test::TestResult) {
    writeln!(w,
             "{:.17}\t{:.17}\t{:.17}\t{}",
             result.statistic,
             result.reject_probability,
             result.critical_value,
             result.is_rejected as i32).unwrap();
}
