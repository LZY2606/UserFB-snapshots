#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
c++ -std=c++17 -UNDEBUG -O2 -I . task_support/fixed_probe.cpp -o "$out/probe"
"$out/probe"
test -s task_support/regression.cpp
c++ -std=c++17 -UNDEBUG -O2 -I . -Dmain=task_user_main -include task_support/check.h -c task_support/regression.cpp -o "$out/regression.o"
c++ -std=c++17 -I . -x c++ -c task_support/test_runner.c -o "$out/runner.o"
c++ "$out/regression.o" "$out/runner.o"  -o "$out/regression"
"$out/regression" >"$out/log"
cat "$out/log"
grep -Eq '^TASK_CONTENT_DONE checks=[1-9][0-9]*$' "$out/log"
