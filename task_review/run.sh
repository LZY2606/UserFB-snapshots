#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
log=$(mktemp)
trap 'rm -f "$log"' EXIT
bash -c 'bash task_support/run.sh target' 2>&1 | tee "$log"
grep -E 'TASK_GROUP_DONE TestTask[A-Za-z0-9_/]* checks=[1-9][0-9]*' "$log" >/dev/null

if grep -Eq -- '--- SKIP: TestTask|"Action":"skip".*"Test":"TestTask' "$log"; then
 echo 'target includes skipped cases' >&2
 exit 1
fi
