#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/roam_target.c; fi
mkdir -p .task-build
cc -std=c99 -O1 -I. task_support/baseline.c -lm -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s terrain/roam.h
test -s terrain/roam.c
test -s examples/roam.c
cc -std=c99 -Werror=implicit-function-declaration -DOLIVEC_IMPLEMENTATION -O1 -I. -include terrain/roam.h terrain/roam.c task_support/api_probe.c -lm -o .task-build/api_probe
.task-build/api_probe
cc -std=c99 -Werror=implicit-function-declaration -DOLIVEC_IMPLEMENTATION -O1 -I. -include terrain/roam.h terrain/roam.c tests/roam_target.c task_support/driver.c -lm -o .task-build/target
cc -std=c99 -Werror=implicit-function-declaration -DOLIVEC_IMPLEMENTATION -O1 -I. -include terrain/roam.h terrain/roam.c examples/roam.c -lm -o .task-build/demo
cc -std=c99 -O1 task_support/ppm_check.c -o .task-build/ppm_check
mkdir -p .task-build/output
rm -f .task-build/output/near.ppm .task-build/output/far.ppm
.task-build/demo .task-build/output
test -s .task-build/output/near.ppm
test -s .task-build/output/far.ppm
.task-build/ppm_check .task-build/output/near.ppm
.task-build/ppm_check .task-build/output/far.ppm
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in topology adaptation render; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
