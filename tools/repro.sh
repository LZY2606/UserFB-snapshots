#!/usr/bin/env bash
# Reproduce the field reports: the same scan smoothed with positions in two
# different units, a data logger series with unix timestamps, and grid timing.
set -u
cd "$(dirname "$0")/.."
cargo build --release --quiet --example smooth_csv --example grid_smooth || exit 1
BIN=${CARGO_TARGET_DIR:-target}/release/examples
D=examples/data
T=$(mktemp -d)

echo "== line scan, positions in nanometres vs the same positions in metres"
"$BIN/smooth_csv" "$D/scan_nm.csv" auto "$D/scan_query_nm.txt" > "$T/a" 2>&1
"$BIN/smooth_csv" "$D/scan_m.csv" auto "$D/scan_query_m.txt" > "$T/b" 2>&1
head -n 1 "$T/a"; head -n 1 "$T/b"
paste -d, <(tail -n +2 "$T/a") <(tail -n +2 "$T/b") | awk -F, '
  { d = $1 - $2; if (d < 0) d = -d; if (d > m) { m = d; at = NR } }
  END { printf "largest difference between the two fits: %.3e (query #%d)\n", m, at }'
rm -f "$T/a" "$T/b"; rmdir "$T"

echo "== data logger with unix timestamps"
"$BIN/smooth_csv" "$D/logger_epoch.csv" auto 2>&1 | head -n 3

echo "== grid smoothing time"
"$BIN/grid_smooth" 600 3
