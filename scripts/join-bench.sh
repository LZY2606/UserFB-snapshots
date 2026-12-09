#!/usr/bin/env bash
# Enrich the order log with the SKU catalog and report CPU time / peak memory.
set -euo pipefail
cd "$(dirname "$0")/.."
DATA=${DATA:-bench-data}
cargo build --release
[ -f "$DATA/orders.csv" ] || python3 scripts/gen-orders.py "$DATA"
ls -l "$DATA"
XSV=./target/release/xsv
echo "== xsv cat rows orders.csv (reference: read + write every row once)"
/usr/bin/time -l "$XSV" cat rows "$DATA/orders.csv" -o "$DATA/cat.csv" 2>&1 \
  | grep -E 'real|maximum resident|instructions retired'
echo "== xsv join --left sku orders.csv sku skus.csv"
/usr/bin/time -l "$XSV" join --left sku "$DATA/orders.csv" sku "$DATA/skus.csv" -o "$DATA/enriched.csv" 2>&1 \
  | grep -E 'real|maximum resident|instructions retired'
wc -l "$DATA/enriched.csv"
