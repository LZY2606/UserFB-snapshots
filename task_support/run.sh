#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then
  test -s task_support/regression.mjs
  node task_support/material-entry.mjs
  report=$(mktemp)
  trap 'rm -f "$report"' EXIT
  node --import ./task_support/taskcheck.mjs --test --test-reporter=tap task_support/regression.mjs >"$report"
  cat "$report"
  for group in junctionPlanes crossCell tiePolicy; do
    grep -Eq "^ok [1-9][0-9]* - ${group}$" "$report"
  done
  grep -Eq '^# pass [1-9][0-9]*$' "$report"
  grep -Eq '^# fail 0$' "$report"
  grep -Eq '^# cancelled 0$' "$report"
  grep -Eq '^# skipped 0$' "$report"
  grep -Eq '^# todo 0$' "$report"
  grep -Eq 'TASK_ASSERTIONS_DONE checks=[1-9][0-9]*' "$report"
fi
node task_support/baseline.mjs
