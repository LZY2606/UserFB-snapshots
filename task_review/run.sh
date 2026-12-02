#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
log=$(mktemp)
trap 'rm -f "$log"' EXIT
export TASK_REVIEW_TARGET='checks/foliage_coverage.cpp'
export TASK_REVIEW_ROOT="$PWD"
export TASK_REVIEW_CC=$(command -v cc)
export TASK_REVIEW_CXX=$(command -v c++)
export PATH="$PWD/task_review/bin:$PATH"
bash -c 'test -s checks/foliage_coverage.cpp && b=$(mktemp -d) && trap '\''rm -rf "$b"'\'' EXIT && c++ -std=c++17 -O2 -I. checks/foliage_coverage.cpp -Iexternal -o "$b/checks" && "$b/checks"' 2>&1 | tee "$log"
grep -E '^TASK_REVIEW_COMPLETE cases=[1-9][0-9]*$' "$log" >/dev/null
