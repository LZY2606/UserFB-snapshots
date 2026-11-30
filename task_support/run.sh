#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/regression.c; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s Source/tessadvection.c
  cc -std=c11 -IInclude -I. task_support/fixed-consumer.c Source/bucketalloc.c Source/dict.c Source/geom.c Source/mesh.c Source/priorityq.c Source/sweep.c Source/tess.c Source/tessadvection.c -lm -o .task-build/fixed-consumer
  .task-build/fixed-consumer
  cc -std=c11 -IInclude -I. task_support/driver.c task_support/regression.c Source/bucketalloc.c Source/dict.c Source/geom.c Source/mesh.c Source/priorityq.c Source/sweep.c Source/tess.c Source/tessadvection.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in transportDirection transportSealed transportBudget; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
cc -std=c11 -IInclude -I. task_support/baseline.c Source/bucketalloc.c Source/dict.c Source/geom.c Source/mesh.c Source/priorityq.c Source/sweep.c Source/tess.c -lm -o .task-build/baseline
.task-build/baseline
