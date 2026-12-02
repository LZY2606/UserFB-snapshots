#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
# Environment-specific wrapper binaries (for example a sandbox-friendly
# mktemp shim) live in task_review/bin; put them on PATH before the first
# mktemp call below.
export PATH="$PWD/task_review/bin:$PATH"
log=$(mktemp)
trap 'rm -f "$log"' EXIT
export TASK_REVIEW_TARGET='task_checks/target.cpp'
export TASK_REVIEW_ROOT="$PWD"
export TASK_REVIEW_CC=$(command -v cc)
export TASK_REVIEW_CXX=$(command -v c++)
bash -c 'bash task_checks/run.sh target' 2>&1 | tee "$log"
grep -E '^TASK_REVIEW_COMPLETE cases=[1-9][0-9]*$' "$log" >/dev/null
