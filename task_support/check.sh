#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
export NODE_PATH=vendor
node task_support/fixed_probe.mjs
test -s task_support/regression.test.mjs
out=$(mktemp "${TMPDIR:-/tmp}/task-support-check.XXXXXX")
trap 'rm -f "$out"' EXIT
# Node 24/26 default to the spec reporter even when stdout is redirected; the
# summary greps below target TAP's "# tests/pass/fail" lines, so request TAP.
node --test --test-reporter=tap task_support/regression.test.mjs >"$out" 2>&1 || { cat "$out"; exit 1; }
cat "$out"
grep -Eq '^# (pass|tests) [1-9][0-9]*$' "$out"
grep -Eq '^# fail 0$' "$out"
if grep -Eq '^# (skipped|todo) [1-9]' "$out"; then exit 2; fi

grep -Eq "TASK_ASSERTIONS_DONE checks=[1-9][0-9]*" "$out"
