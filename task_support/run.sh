#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/explore_cases.c; fi
cmake -S . -B .task-build/cmake -DBDD_INCLUDE_TOOL=OFF -DBDD_INCLUDE_ISAGENERATOR_X86=OFF -DBDD_INCLUDE_TESTS=OFF -DCMAKE_BUILD_TYPE=Debug
cmake --build .task-build/cmake --target bdshemu -j 2
if [[ $mode == target ]]; then
  cc -std=c11 -I. -Iinc task_support/driver.c tests/explore_cases.c .task-build/cmake/libbdshemu.a .task-build/cmake/libbddisasm.a -o .task-build/target
  output_log=$(mktemp "${TMPDIR:-/tmp}/shemu_target.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in isolation origins limits; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
cc -std=c11 -Iinc task_support/baseline.c .task-build/cmake/libbdshemu.a .task-build/cmake/libbddisasm.a -o .task-build/baseline
.task-build/baseline
