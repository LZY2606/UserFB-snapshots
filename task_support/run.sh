#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/task_regression.c; fi
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
mkdir -p .task-build

cc -std=c11 -D_DEFAULT_SOURCE -I. -Iinclude src/attdet.c src/bits.c src/bwdet.c src/energy.c src/lc3.c src/ltpf.c src/mdct.c src/plc.c src/sns.c src/spec.c src/tables.c src/tns.c task_support/baseline.c -lm -o "$dir/baseline"
if [[ $mode == target ]]; then
  test -s src/lc3_group.c
test -s include/lc3_group.h
cc -std=c11 -D_DEFAULT_SOURCE -I. -Iinclude src/attdet.c src/bits.c src/bwdet.c src/energy.c src/lc3.c src/ltpf.c src/mdct.c src/plc.c src/sns.c src/spec.c src/tables.c src/tns.c src/lc3_group.c task_support/api_probe.c -lm -o "$dir/api"
"$dir/api"
cc -std=c11 -D_DEFAULT_SOURCE -I. -Iinclude src/attdet.c src/bits.c src/bwdet.c src/energy.c src/lc3.c src/ltpf.c src/mdct.c src/plc.c src/sns.c src/spec.c src/tables.c src/tns.c src/lc3_group.c task_support/driver.c tests/task_regression.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -rf "$dir"; rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in GroupPlayout; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
"$dir/baseline"
