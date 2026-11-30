#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/range_cases.cc; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  c++ -std=c++11 -DXVC_HIGH_BITDEPTH=1 -I. -Isrc -Itask_support task_support/driver.c tests/range_cases.cc .task-build/cmake/src/libxvcdec.a .task-build/cmake/src/libxvcenc.a -pthread -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in plan slots schedule compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/baseline.sh
if [[ $mode == target ]]; then bash task_support/target_extra.sh; fi
