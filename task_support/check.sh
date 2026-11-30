#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
cc -std=c99 -UNDEBUG -O2 -I src task_support/fixed_probe.c -o "$out/probe"
"$out/probe"
test -s task_support/regression.c
cc -std=c99 -UNDEBUG -O2 -I src -Dmain=task_user_main -include task_support/check.h -c task_support/regression.c -o "$out/regression.o"
cc -std=c99 -I src -x c -c task_support/test_runner.c -o "$out/runner.o"
cc "$out/regression.o" "$out/runner.o" -lm -o "$out/regression"
"$out/regression" >"$out/log"
cat "$out/log"
grep -Eq '^TASK_CONTENT_DONE checks=[1-9][0-9]*$' "$out/log"
