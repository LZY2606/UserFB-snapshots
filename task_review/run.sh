#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
log=$(mktemp)
trap 'rm -f "$log"' EXIT
export TASK_REVIEW_TARGET='checks/tiled_polygon.cpp'
export TASK_REVIEW_ROOT="$PWD"
export TASK_REVIEW_CC=$(command -v cc)
export TASK_REVIEW_CXX=$(command -v c++)
export PATH="$PWD/task_review/bin:$PATH"
bash -c 'test -s src/earcut_tiles.cpp && test -s checks/tiled_polygon.cpp && b=$(mktemp -d) && trap '\''rm -rf "$b"'\'' EXIT && c++ -std=c++17 -O2 -I. checks/tiled_polygon.cpp  src/earcut_tiles.cpp -o "$b/checks" && "$b/checks"' 2>&1 | tee "$log"
grep -E '^TASK_REVIEW_COMPLETE cases=[1-9][0-9]*$' "$log" >/dev/null
