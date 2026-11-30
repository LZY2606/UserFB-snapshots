#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s unit_tests/pes_optional_data_test.cpp; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  c++ -std=c++17 -O2 -pthread -Impegts -I. -x c++ -c task_support/driver.c -o .task-build/driver.o
c++ -std=c++17 -O2 -pthread -Impegts -I. unit_tests/pes_optional_data_test.cpp .task-build/driver.o mpegts/*.cpp -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  if grep -q '^FAIL ' "$output_log"; then exit 4; fi
  for group in decode roundtrip compatibility; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/production-baseline.sh
