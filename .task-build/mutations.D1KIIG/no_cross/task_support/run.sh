#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/rext_residual_cases.cc; fi
mkdir -p .task-build
cmake -S . -B .task-build/cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DENABLE_SIMD=OFF -DENABLE_SDL=OFF -DENABLE_DECODER=OFF -DENABLE_ENCODER=OFF -DENABLE_SHERLOCK265=OFF -DENABLE_INTERNAL_DEVELOPMENT_TOOLS=OFF -DWITH_FUZZERS=OFF
cmake --build .task-build/cmake --clean-first --target de265 -j 4
c++ -std=c++17 -DLIBDE265_STATIC_BUILD -I. -I.task-build/cmake task_support/baseline.cc .task-build/cmake/libde265/libde265.a -pthread -lm -o .task-build/baseline
if [[ $mode == target ]]; then
  bash task_support/link_cases.sh . .task-build/cmake .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in syntax residual reference; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == target ]]; then bash task_support/mutations.sh; fi
.task-build/baseline
