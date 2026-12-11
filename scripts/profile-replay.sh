#!/usr/bin/env bash
# Folds a synthetic C++ service profile with inferno-collapse-perf and prints what it cost.
# usage: scripts/profile-replay.sh [samples] [threads]
set -euo pipefail
cd "$(dirname "$0")/.."
SAMPLES="${1:-30000}"
THREADS="${2:-1}"
cargo build --release --bin inferno-collapse-perf >&2
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
python3 scripts/gen_service_profile.py 1 "$SAMPLES" > "$TMP/profile.txt"
echo "input: $(wc -c < "$TMP/profile.txt" | tr -d ' ') bytes, $SAMPLES samples"
/usr/bin/time -l target/release/inferno-collapse-perf -n "$THREADS" "$TMP/profile.txt" > "$TMP/folded.txt" 2> "$TMP/time.txt"
grep -E 'real|instructions retired|maximum resident' "$TMP/time.txt"
echo "folded stacks: $(wc -l < "$TMP/folded.txt" | tr -d ' ')  sha256: $(shasum -a 256 "$TMP/folded.txt" | cut -c1-16)"
