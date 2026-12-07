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
# Accept both the classic TAP summary ('# pass N' on Node <=20) and the default spec reporter summary
# ('ℹ pass N' on newer Node); both express the same pass/fail counts.
grep -Eq '^(#|ℹ) (pass|tests) [1-9][0-9]*$' "$out"
grep -Eq '^(#|ℹ) fail 0$' "$out"
if grep -Eq '^(#|ℹ) (skipped|todo) [1-9]' "$out"; then exit 2; fi

grep -Eq "TASK_ASSERTIONS_DONE checks=[1-9][0-9]*" "$out"
