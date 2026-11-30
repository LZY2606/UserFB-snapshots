#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
if [[ $mode == target ]]; then
  cc -std=c99 -O2 -I. hydrogen.c task_support/contract.c -o "$work/contract"
  "$work/contract"
fi
cc -std=c99 -O2 -I. hydrogen.c task_support/baseline.c -o "$work/baseline"
if [[ $mode == target ]]; then
  test -s task_support/target.c
  cc -std=c99 -O2 -I. hydrogen.c task_support/driver.c task_support/target.c -o "$work/target"
  output_log=$(mktemp)
  trap 'rm -f "$output_log"; rm -rf "$work"' EXIT
  set +e
  "$work/target" >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in normal boundary; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
"$work/baseline"
