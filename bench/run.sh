#!/usr/bin/env bash
# Build the event enrichment replay against src/ and run it on a generated batch.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${BENCH_OUT:-$ROOT/build/bench}"
mkdir -p "$OUT"
cc -O2 -I"$ROOT/src" "$ROOT/src/yyjson.c" "$ROOT/bench/event_bench.c" -o "$OUT/event_bench"
[ -f "$OUT/events.json" ] || python3 "$ROOT/bench/gen_events.py" "$OUT/events.json" "$@"
"$OUT/event_bench" "$OUT/events.json"
