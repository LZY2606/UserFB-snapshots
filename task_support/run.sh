#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/cng_contract.c; fi
cmake -S . -B .task-build -DBUILD_SHARED_LIBS=OFF -DENABLE_STRICT=OFF -DENABLE_UNIT_TESTS=OFF >/dev/null
cmake --build .task-build --target bcg729 -j 2 >/dev/null
cc -std=c99 -O2 -Iinclude -Isrc task_support/baseline.c .task-build/src/libbcg729.a -lm -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s tests/cng_reference.c
  cc -std=c99 -O2 -I. -Iinclude -Isrc task_support/driver.c tests/cng_contract.c tests/cng_reference.c .task-build/src/libbcg729.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in excitation timeline isolation; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
