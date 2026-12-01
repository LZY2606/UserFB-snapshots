#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/elliptic_arc.cpp; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  bash task_support/link.sh .task-build/normal task_support/normal.cpp
else
  bash task_support/link.sh .task-build/baseline task_support/baseline.cpp
fi
if [[ $mode == target ]]; then
  test -s examples/elliptic_arc.cpp
bash task_support/link.sh .task-build/api_probe task_support/api_probe.cpp
.task-build/api_probe
bash task_support/link.sh .task-build/example examples/elliptic_arc.cpp
c++ -std=c++17 -O1 task_support/svg_check.cpp -o .task-build/svg_check
rm -f .task-build/elliptic-example.svg
.task-build/example .task-build/elliptic-example.svg
test -s .task-build/elliptic-example.svg
.task-build/svg_check .task-build/elliptic-example.svg
bash task_support/link.sh .task-build/target task_support/driver.c task_tests/elliptic_arc.cpp
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in entity_solver tangency conic_output; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == target ]]; then .task-build/normal; else .task-build/baseline; fi
