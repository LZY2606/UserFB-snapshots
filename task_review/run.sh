#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
log=$(mktemp "${TMPDIR:-/tmp}/task-review.XXXXXXXX")
trap 'rm -f "$log"' EXIT
node task_review/js-driver.cjs 'task_checks/target.js' 2>&1 | tee "$log"
grep -E '^TASK_REVIEW_COMPLETE checks=[1-9][0-9]*$' "$log" >/dev/null
