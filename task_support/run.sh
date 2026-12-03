#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/joint_intra_contract.c; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  cc -std=c11 -O2 -DCMAKE_BUILD -DKVZ_BIT_DEPTH=8 -I. -Isrc -Isrc/extras -Itask_support tests/joint_intra_contract.c task_support/driver.c .task-build/codec/libkvazaar.a -lm -lpthread -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in optimality commit compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
