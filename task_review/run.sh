#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
log=$(mktemp 2>/dev/null || mktemp "${TMPDIR:-/tmp}/soundbox-review.XXXXXX")
trap 'rm -f "$log"' EXIT
node task_review/js-driver.cjs 'checks/selection.cjs' 2>&1 | tee "$log"
grep -E '^TASK_REVIEW_COMPLETE checks=[1-9][0-9]*$' "$log" >/dev/null
