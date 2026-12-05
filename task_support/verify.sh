#!/usr/bin/env bash
set -euo pipefail
test -s "$1"
bash task_support/run.sh baseline
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
cc -O2 -c WDL/fft.c -o "$build/fft.o"
c++ -std=c++17 -O2 -I. "$1" WDL/convoengine.cpp "$build/fft.o" -lm -o "$build/probe"
"$build/probe" | tee "$build/output"
grep -Fx TASK_TARGET_OK "$build/output"
