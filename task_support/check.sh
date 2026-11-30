#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
export NODE_PATH=vendor
node --import ./task_support/ts-hook.mjs task_support/fixed_probe.mjs
test -s task_support/regression.test.mjs
out=$(mktemp)
trap 'rm -f "$out"' EXIT
node --import ./task_support/ts-hook.mjs --test task_support/regression.test.mjs >"$out" 2>&1 || { cat "$out"; exit 1; }
cat "$out"
grep -Eq '^# (pass|tests) [1-9][0-9]*$' "$out"
grep -Eq '^# fail 0$' "$out"
if grep -Eq '^# (skipped|todo) [1-9]' "$out"; then exit 2; fi

grep -Eq "TASK_ASSERTIONS_DONE checks=[1-9][0-9]*" "$out"
