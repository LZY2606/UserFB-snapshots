#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/projected_visibility.cpp; fi
mkdir -p .task-build
if [[ $mode == baseline ]]; then c++ -std=c++17 -O0 -I. -Ieigenlib task_support/baseline.cpp -o .task-build/baseline; fi
if [[ $mode == target ]]; then
  test -s wrap/visibility/projected_visibility.h
test -s wrap/visibility/projected_visibility.cpp
test -s examples/projected_visibility.cpp
c++ -std=c++17 -I. -x c++ -c task_support/driver.c -o .task-build/driver.o
c++ -std=c++17 -O0 -I. -Ieigenlib -include wrap/visibility/projected_visibility.h tests/projected_visibility.cpp wrap/visibility/projected_visibility.cpp .task-build/driver.o -o .task-build/target
c++ -std=c++17 -O0 -I. -Ieigenlib task_support/consumer.cpp wrap/visibility/projected_visibility.cpp -o .task-build/consumer
.task-build/consumer
c++ -std=c++17 -O0 -I. -Ieigenlib examples/projected_visibility.cpp wrap/visibility/projected_visibility.cpp -o .task-build/example
mkdir -p .task-build/example-output
rm -f .task-build/example-output/before.obj .task-build/example-output/hidden.obj .task-build/example-output/restored.obj .task-build/example-output/cells.json
.task-build/example .task-build/example-output
for output in before.obj hidden.obj restored.obj cells.json; do test -s .task-build/example-output/$output; done
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in arrangement updates export; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; else c++ -std=c++17 -O0 -I. -Ieigenlib task_support/baseline.cpp -o .task-build/baseline && .task-build/baseline; fi
