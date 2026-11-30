#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d 2>/dev/null || mktemp -d "${TMPDIR:-/tmp}/run.XXXXXX")
trap 'rm -rf "$work"' EXIT
export NODE_PATH="$PWD/vendor/node"
if [[ ${1:-baseline} == target ]]; then
  node task_support/contract.cjs
  test -s task_support/target.test.cjs
  node --test --test-reporter tap task_support/target.test.cjs | tee "$work/tap"
  grep -Eq '^ok [1-9][0-9]* - normal$' "$work/tap"
  grep -Eq '^ok [1-9][0-9]* - boundary$' "$work/tap"
  grep -Eq '^# fail 0$' "$work/tap"
  grep -Eq '^# skipped 0$' "$work/tap"
  grep -Eq '^# todo 0$' "$work/tap"
  grep -Eq '^# TASK_GROUP_DONE normal checks=[1-9][0-9]*$' "$work/tap"
  grep -Eq '^# TASK_GROUP_DONE boundary checks=[1-9][0-9]*$' "$work/tap"
fi
node task_support/baseline.cjs
