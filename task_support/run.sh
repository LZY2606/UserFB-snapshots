#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/coupling_cases.c; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  cc -std=gnu99 -O2 -DHAVE_INTTYPES_H -DMAX_NUM_THREADS=1 -I. -Ilibaften -Ivendor/a52dec/include -Ivendor/a52dec/liba52 -Itask_support task_support/driver.c tests/coupling_cases.c .task-build/libaften.a .task-build/liba52.a -lm -o .task-build/target
  output_log=$(mktemp 2>/dev/null || echo .task-build/target-output.log)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in spectrum syntax budget compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; fi
