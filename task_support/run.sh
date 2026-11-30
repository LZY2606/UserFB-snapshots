#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/multi_encoder_contract.c; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  test -s examples/multi_encode.c
cc -std=c11 -O2 -I. -Iinclude -Isrc -DLC3_MULTI_TESTING=1 -include include/lc3_multi.h task_support/driver.c tests/multi_encoder_contract.c .task-build/obj-target/*.o -lm -o .task-build/target
cc -std=c11 -O2 -I. -Iinclude -Isrc -DTASK_NEW_API=1 task_support/witness.c .task-build/obj-target/*.o -lm -o .task-build/api-consumer
.task-build/api-consumer
cc -std=c11 -O2 -I. -Iinclude -Isrc -DTASK_NEW_API=1 -DTASK_CHECK_SHARED=1 task_support/witness.c .task-build/obj-target/*.o -lm -o .task-build/sharing-consumer
cc -std=c11 -O2 -I. -Iinclude -Isrc examples/multi_encode.c .task-build/obj-target/*.o -lm -o .task-build/example
example_output=$(mktemp .task-build/multi.XXXXXX)
.task-build/example "$example_output"
test -s "$example_output"
awk -F, 'NF>=4 && $1 ~ /^[0-9]+$/ && $2+0>0 && $3+0>0 {n++} END{exit !(n>=3)}' "$example_output"
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in bitstreams history atomic; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; fi
