#!/usr/bin/env bash
# Profile the optimized bench with macOS sample, all inside one sandbox command.
set -u
cd "$(dirname "$0")"
BIN="${1:-./stagnant_opt2}"
HOURS="${2:-20000}"
"$BIN" 0.0001 1.0e-8 "$HOURS" 300 > sample_run_out.txt 2>&1 &
PID=$!
sleep 1
sample "$PID" 6 -file sample_hot.txt >/dev/null 2>&1
kill "$PID" 2>/dev/null
sleep 0.2
kill -9 "$PID" 2>/dev/null
echo "sample done for pid $PID"
