#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/balance_cases.cpp; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  test -s SkeletalAnimation/Balance.h
test -s SkeletalAnimation/Balance.cpp
test -s examples/balance_cpu.cpp
c++ -std=c++17 -O0 -include cstring -I. -Ivendor/glm -include SkeletalAnimation/Balance.h task_support/consumer.cpp .task-build/libsa.a -o .task-build/consumer
.task-build/consumer
c++ -std=c++17 -O0 -include cstring -I. -Ivendor/glm -include SkeletalAnimation/Balance.h examples/balance_cpu.cpp .task-build/libsa.a -o .task-build/example
.task-build/example > .task-build/example.log
cat .task-build/example.log
grep -qx SA_BALANCE_DEMO_OK .task-build/example.log
c++ -std=c++17 -O0 -include cstring -I. -Ivendor/glm -include SkeletalAnimation/Balance.h tests/balance_cases.cpp task_support/driver.c .task-build/libsa.a -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in equilibrium coupling pipeline; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
