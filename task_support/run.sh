#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/task_regression.c; fi
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
mkdir -p .task-build

cc -std=c11 -I.  task_support/baseline.c -lm -o "$dir/baseline"
if [[ $mode == target ]]; then
  test -s qoa_player.c
test -s qoa_player.h
cc -std=c11 -I.  qoa_player.c task_support/api_probe.c -lm -o "$dir/api"
"$dir/api"
cc -std=c11 -I.  qoa_player.c task_support/driver.c tests/task_regression.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -rf "$dir"; rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in LiveRateGrid; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
"$dir/baseline"
