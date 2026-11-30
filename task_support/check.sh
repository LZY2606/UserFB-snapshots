#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
export NODE_PATH=vendor
node task_support/fixed_probe.mjs
test -s task_support/regression.test.mjs
# Use an explicit template under $TMPDIR: a bare mktemp on macOS ignores
# TMPDIR and falls back to a per-user path that may not be writable.
out=$(mktemp "${TMPDIR:-/tmp}/safe-regex-check.XXXXXX")
trap 'rm -f "$out"' EXIT
node --test --test-reporter tap task_support/regression.test.mjs >"$out" 2>&1 || { cat "$out"; exit 1; }
cat "$out"
grep -Eq '^# (pass|tests) [1-9][0-9]*$' "$out"
grep -Eq '^# fail 0$' "$out"
if grep -Eq '^# (skipped|todo) [1-9]' "$out"; then exit 2; fi

grep -Eq "TASK_ASSERTIONS_DONE checks=[1-9][0-9]*" "$out"
