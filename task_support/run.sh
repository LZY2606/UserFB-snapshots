#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/regression.c; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s src/jc_voronoi_natural.c
  cc -std=c11 -I. task_support/fixed-consumer.c task_support/upstream-unit.c src/jc_voronoi_natural.c -lm -o .task-build/fixed-consumer
  .task-build/fixed-consumer
  cc -std=c11 -I. task_support/driver.c task_support/regression.c task_support/upstream-unit.c src/jc_voronoi_natural.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in naturalWeights naturalContinuity naturalLifetime; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
cc -std=c11 -I. task_support/baseline.c task_support/upstream-unit.c -lm -o .task-build/baseline
.task-build/baseline
