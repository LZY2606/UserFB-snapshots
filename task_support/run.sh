#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/guard_cases.cpp; fi
guard=0
if [[ $mode == target ]]; then guard=1; fi
DIEHARD_GUARDED_LARGE=$guard bash task_support/build.sh
c++ -std=c++20 -pthread -Isrc -Isrc/include -Isrc/include/layers -Isrc/include/util -Isrc/include/math -Isrc/include/static -Isrc/include/rng -Ivendor/Heap-Layers -Ivendor/printf task_support/baseline.cpp .task-build/libdiehard.a -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s examples/guard_fault.cpp
c++ -std=c++20 -pthread -Isrc -Isrc/include -Isrc/include/layers -Isrc/include/util -Isrc/include/math -Isrc/include/static -Isrc/include/rng -Ivendor/Heap-Layers -Ivendor/printf -I. tests/guard_cases.cpp -x c++ task_support/driver.c -x none .task-build/libdiehard.a -o .task-build/target
c++ -std=c++20 -pthread -Isrc -Isrc/include -Isrc/include/layers -Isrc/include/util -Isrc/include/math -Isrc/include/static -Isrc/include/rng -Ivendor/Heap-Layers -Ivendor/printf -I. examples/guard_fault.cpp .task-build/libdiehard.a -o .task-build/guard_fault
  output_log=$(mktemp "${TMPDIR:-/tmp}/diehard-target.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in layout signals concurrency; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
