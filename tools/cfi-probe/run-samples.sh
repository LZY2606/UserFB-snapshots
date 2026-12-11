#!/usr/bin/env bash
# Build the probe and run it over every bundle in samples/.
set -u
cd "$(dirname "$0")"
cargo build --release -q || exit 1
BIN="${CARGO_TARGET_DIR:-target}/release/cfi-probe"
for f in samples/*.cfiq; do
  echo "== $f"
  "$BIN" "$f" | tail -n 2
  echo "exit=${PIPESTATUS[0]}"
done
