#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
log=$(mktemp 2>/dev/null) || log=""
if [ -z "${log:-}" ]; then
  # Fallback for sandboxes where the platform temp directory is not writable.
  log="$PWD/.task-review-log.$$"
  : > "$log"
fi
trap 'rm -f "$log"' EXIT
export TASK_REVIEW_TARGET='task_checks/target.c'
export TASK_REVIEW_ROOT="$PWD"
export TASK_REVIEW_CC=$(command -v cc)
export TASK_REVIEW_CXX=$(command -v c++)
export PATH="$PWD/task_review/bin:$PATH"
for digit_config in MP_32BIT MP_64BIT; do
 export CFLAGS="-D$digit_config"
 bash -c 'bash task_checks/run.sh target' 2>&1 | tee "$log"
 grep -E '^TASK_REVIEW_COMPLETE cases=[1-9][0-9]*$' "$log" >/dev/null
done
grep -E '^TASK_REVIEW_COMPLETE cases=[1-9][0-9]*$' "$log" >/dev/null
