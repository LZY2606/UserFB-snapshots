#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
log=$(mktemp)
trap 'rm -f "$log"' EXIT
export TASK_REVIEW_TARGET='tests/voxel_material_interfaces.cpp'
export TASK_REVIEW_ROOT="$PWD"
export TASK_REVIEW_CC=$(command -v cc)
export TASK_REVIEW_CXX=$(command -v c++)
export PATH="$PWD/task_review/bin:$PATH"
bash -c 'bash task_baseline/run.sh target' 2>&1 | tee "$log"
grep -E '^TASK_REVIEW_COMPLETE cases=[1-9][0-9]*$' "$log" >/dev/null
