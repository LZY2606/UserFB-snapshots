#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export BUILD_DIR="$work/build"
node vendor/typescript/lib/tsc.js --target ES2020 --module commonjs --strict --skipLibCheck --outDir "$BUILD_DIR" parser.ts evaluator.ts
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
