#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/row_delivery.c; fi
cmake -S . -B .task-build -DCMAKE_BUILD_TYPE=Release > .task-cmake.log 2>&1
cmake --build .task-build -j 4 >> .task-cmake.log 2>&1
if [[ $mode == target ]]; then
  cc -std=c11 -O2 -pthread -I. -Iinclude -Itask_support/config tests/row_delivery.c task_support/driver.c .task-build/libtaskdav1d.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in rows threads lifetime; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
