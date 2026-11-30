#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s test/collision_cases.c; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  test -s ik/include/public/ik/collision.h
test -s ik/src/collision.c
test -s examples/collision_cpu.c
cc -std=c11 -O1 -I. -Itask_support/generated -Iik/include/public -Iik/include/private -include ik/collision.h task_support/consumer.c .task-build/libik.a -lm -o .task-build/consumer
.task-build/consumer
cc -std=c11 -O1 -I. -Itask_support/generated -Iik/include/public -Iik/include/private -include ik/collision.h examples/collision_cpu.c .task-build/libik.a -lm -o .task-build/example
.task-build/example > .task-build/example.log
cat .task-build/example.log
grep -qx IK_COLLISION_DEMO_OK .task-build/example.log
cc -std=c11 -O1 -I. -Itask_support/generated -Iik/include/public -Iik/include/private -include ik/collision.h test/collision_cases.c task_support/driver.c .task-build/libik.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in geometry optimality pipeline; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
