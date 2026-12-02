#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
: "${TMPDIR:=/tmp}"
export TMPDIR
log=$(mktemp "${TMPDIR%/}/task_review.XXXXXX")
trap 'rm -f "$log"' EXIT
export TASK_REVIEW_TARGET='checks/periodic_flow.cpp'
export TASK_REVIEW_ROOT="$PWD"
export TASK_REVIEW_CC=$(command -v cc)
export TASK_REVIEW_CXX=$(command -v c++)
export PATH="$PWD/task_review/bin:$PATH"
bash -c 'test -s Cpp/FastNoiseFlow.cpp && test -s checks/periodic_flow.cpp && b=$(mktemp -d "${TMPDIR%/}/task_review.XXXXXX") && trap '\''rm -rf "$b"'\'' EXIT && c++ -std=c++17 -O2 -I. checks/periodic_flow.cpp  Cpp/FastNoiseFlow.cpp -o "$b/checks" && "$b/checks"' 2>&1 | tee "$log"
grep -E '^TASK_REVIEW_COMPLETE cases=[1-9][0-9]*$' "$log" >/dev/null
