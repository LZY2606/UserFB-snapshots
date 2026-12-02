#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/regression.cpp; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  bash task_support/build_cpu.sh
c++ -std=c++14 -O2 -pthread -Isrc -I. -I. -x c++ -c task_support/driver.c -o .task-build/driver.o
c++ -std=c++14 -O2 -pthread -Isrc -I. -I. tests/regression.cpp .task-build/driver.o @.task-build/objects.rsp -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  if grep -q '^FAIL ' "$output_log"; then exit 4; fi
  for group in covered_intervals rays compatibility; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/production-baseline.sh
