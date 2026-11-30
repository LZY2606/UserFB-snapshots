#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/regression.cpp; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s poly2tri/common/surface_field.cc
  c++ -std=c++17 -I. task_support/fixed-consumer.cpp poly2tri/common/shapes.cc poly2tri/sweep/advancing_front.cc poly2tri/sweep/cdt.cc poly2tri/sweep/sweep.cc poly2tri/sweep/sweep_context.cc poly2tri/common/surface_field.cc -lm -o .task-build/fixed-consumer
  .task-build/fixed-consumer
  c++ -std=c++17 -I. task_support/driver.c task_support/regression.cpp poly2tri/common/shapes.cc poly2tri/sweep/advancing_front.cc poly2tri/sweep/cdt.cc poly2tri/sweep/sweep.cc poly2tri/sweep/sweep_context.cc poly2tri/common/surface_field.cc -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in valueJet smoothInterface creaseInterface; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
c++ -std=c++17 -I. task_support/baseline.cpp poly2tri/common/shapes.cc poly2tri/sweep/advancing_front.cc poly2tri/sweep/cdt.cc poly2tri/sweep/sweep.cc poly2tri/sweep/sweep_context.cc -lm -o .task-build/baseline
.task-build/baseline
