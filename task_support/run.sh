#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s test/allocation_relation_cases.cpp; fi
cmake -S . -B .task-build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS_DEBUG="-O0 -g0" -DUSE_MATCHCOMPILER=Off -DBUILD_TESTING=OFF -DBUILD_GUI=OFF -DDISABLE_DMAKE=ON -DHAVE_RULES=OFF -DCMAKE_DISABLE_FIND_PACKAGE_Boost=ON >/dev/null
cmake --build .task-build -j2
if [[ $mode == target ]]; then
  c++ -std=c++17 -I. -x c++ task_support/driver.c test/allocation_relation_cases.cpp -o .task-build/target
c++ -std=c++17 examples/allocation_relation.cpp -o .task-build/allocation-demo
.task-build/allocation-demo > .task-build/allocation-demo.log
grep -qx ALLOCATION_RELATION_DEMO_OK .task-build/allocation-demo.log
bash task_support/target-observe.sh
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in narrowing paths versions; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/baseline.sh
