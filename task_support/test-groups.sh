#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
output_log=$(mktemp)
trap 'rm -f "$output_log"' EXIT
set +e
node task_support/target-driver.cjs > "$output_log" 2>&1
status=$?
set -e
cat "$output_log"
[[ $status == 0 ]] || exit "$status"
for group in prediction reorder compatibility; do
 grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
done
grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
