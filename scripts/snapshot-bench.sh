#!/usr/bin/env bash
# Generate a synthetic repository snapshot and count it once through the
# library API (examples/snapshot_stats.rs), reporting time, instructions and RSS.
#   usage: scripts/snapshot-bench.sh [files] [seed]
set -euo pipefail
cd "$(dirname "$0")/.."

files=${1:-16000}
seed=${2:-2024}
work=$(mktemp -d "${TMPDIR:-/tmp}/snapshot-bench.XXXXXX")
trap 'rm -rf "$work"' EXIT

python3 scripts/gen_snapshot.py "$seed" "$files" > "$work/snapshot.pack"
cargo build --release --example snapshot_stats >&2
bin="${CARGO_TARGET_DIR:-target}/release/examples/snapshot_stats"

echo "snapshot: $(wc -c < "$work/snapshot.pack" | tr -d ' ') bytes, $files files (seed $seed)"
export RAYON_NUM_THREADS=${RAYON_NUM_THREADS:-2}
if [ "$(uname)" = Darwin ]; then
    /usr/bin/time -l "$bin" "$work/snapshot.pack" > "$work/stats.tsv" 2> "$work/time.txt"
    grep -E '^files|real|instructions retired|maximum resident' "$work/time.txt"
else
    /usr/bin/time -v "$bin" "$work/snapshot.pack" > "$work/stats.tsv" 2> "$work/time.txt"
    grep -E '^files|Elapsed|User time|System time|Maximum resident' "$work/time.txt"
fi
echo "per-file stats digest: $(shasum -a 256 < "$work/stats.tsv" | cut -c1-16)"
