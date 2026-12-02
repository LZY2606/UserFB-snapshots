#!/usr/bin/env bash
set -euo pipefail
test -s "$1"
bash task_support/run.sh baseline
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
cc -std=c11 -Iebur128 "$1" ebur128/ebur128.c ebur128/ebur128/once.pthread.c -pthread -lm -o "$build/probe"
"$build/probe" | tee "$build/output"
grep -Fx TASK_TARGET_OK "$build/output"
