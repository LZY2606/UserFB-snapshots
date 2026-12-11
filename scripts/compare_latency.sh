#!/bin/sh
# Compare the bundled latency samples (integer milliseconds) with ks_i64.
set -e
cd "$(dirname "$0")/.."
cargo build --release -q --bin ks_i64
echo "== day1 vs day2"
./target/release/ks_i64 dat/latency_ms.day1.tsv dat/latency_ms.day2.tsv
echo "== day1 vs day1 + backfilled rows"
./target/release/ks_i64 dat/latency_ms.day1.tsv dat/latency_ms.day1_backfill.tsv
