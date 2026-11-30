#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/timed_integral_contract.c; fi
mkdir -p .task-build
cc -std=c99 -O2 -Wall -I . -c emu76489.c -o .task-build/emu76489.o
cc -std=c99 -O2 -Wall -I . task_support/startpoint.c .task-build/emu76489.o -o .task-build/startpoint
if [[ $mode == target ]]; then
  test -s sng_timed.h
  test -s sng_timed.c
cc -std=c99 -O2 -Wall -I . task_support/driver.c tests/timed_integral_contract.c sng_timed.c .task-build/emu76489.o -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in Integral Noise Timeline; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/startpoint
