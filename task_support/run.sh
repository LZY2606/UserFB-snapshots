#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/task_regression.c; fi
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
mkdir -p .task-build

cc -std=gnu11 -I. -Iebur128 ebur128/ebur128.c ebur128/ebur128/once.simple.c task_support/baseline.c -lm -o "$dir/baseline"
if [[ $mode == target ]]; then
  test -s ebur128/ebur128_dialog.c
test -s ebur128/ebur128_dialog.h
cc -std=gnu11 -I. -Iebur128 ebur128/ebur128.c ebur128/ebur128/once.simple.c ebur128/ebur128_dialog.c task_support/api_probe.c -lm -o "$dir/api"
"$dir/api"
cc -std=gnu11 -I. -Iebur128 ebur128/ebur128.c ebur128/ebur128/once.simple.c ebur128/ebur128_dialog.c task_support/driver.c tests/task_regression.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in DialogGate; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
"$dir/baseline"
