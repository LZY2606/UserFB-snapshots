#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
log=$(mktemp)
trap 'rm -f "$log"' EXIT
export TASK_REVIEW_TARGET='checks/loop_interpolation.c'
export TASK_REVIEW_ROOT="$PWD"
export TASK_REVIEW_CC=$(command -v cc)
export TASK_REVIEW_CXX=$(command -v c++)
export PATH="$PWD/task_review/bin:$PATH"
bash -c 'test -s checks/loop_interpolation.c && b=$(mktemp -d) && trap '\''rm -rf "$b"'\'' EXIT && cc -std=c11 -O2 -I. checks/loop_interpolation.c micromod-c/micromod.c -o "$b/checks" && "$b/checks"' 2>&1 | tee "$log"
grep -E '^TASK_REVIEW_COMPLETE cases=[1-9][0-9]*$' "$log" >/dev/null
