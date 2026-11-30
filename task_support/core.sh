#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/l3_contract.c; fi
mkdir -p .task-build
if [[ $mode == baseline ]]; then
 cc -std=c99 -O2 -I. task_support/baseline.c -lm -o .task-build/baseline
fi
if [[ $mode == target ]]; then
 test -s tests/l3_model.h
 test -s tests/l3_model.c
fi
if [[ $mode == target ]]; then
  cc -std=c99 -O2 -DMINIMP3_NO_SIMD -DMINIMP3_FLOAT_OUTPUT -I. -include tests/l3_model.h task_support/driver.c tests/l3_contract.c tests/l3_model.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in scfsi lsf stream; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; fi
