#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s xvidcore/tests/temporal_aq_contract.c; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  cc -DARCH_IS_GENERIC -DARCH_IS_64BIT -DHAVE_PTHREAD -std=c99 -O2 -I. -Ixvidcore/src -Itask_support xvidcore/tests/temporal_aq_contract.c task_support/driver.c .task-build/codec/libxvidcore.a -lm -lpthread -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in transport projection pipeline; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
