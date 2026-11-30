#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s test/cue_box_layout_test.c; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  cc -std=c99 -DWEBVTT_STATIC=1 -Iinclude -O2 -I. -c task_support/driver.c -o .task-build/driver.o
cc -std=c99 -DWEBVTT_STATIC=1 -Iinclude -O2 -I. test/cue_box_layout_test.c .task-build/driver.o src/libwebvtt/*.c -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  if grep -q '^FAIL ' "$output_log"; then exit 4; fi
  for group in layout boundaries compatibility; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/production-baseline.sh
