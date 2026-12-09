#!/bin/sh
# Replays the stored sample records and the per-record decode workload.
set -u
cd "$(dirname "$0")/.."
cargo build --release --example record_replay -q || exit 1
./target/release/examples/record_replay
echo "== C entry point on samples/flipped_header.lion"
./target/release/examples/record_replay --capi samples/flipped_header.lion lion 333
echo "exit status: $?"
