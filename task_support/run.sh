#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/feature_check.c; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  cc -std=c11 -Iebur128 -Iebur128/queue -I. -c task_support/driver.c -o .task-build/driver.o
cc -std=c11 -Iebur128 -Iebur128/queue -I. task_support/feature_check.c .task-build/driver.o ebur128/ebur128.c ebur128/ebur128/once.pthread.c -pthread -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  if grep -q '^FAIL ' "$output_log"; then exit 4; fi
  for group in gate_history roles partitioning; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/production-baseline.sh
