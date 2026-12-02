#!/usr/bin/env bash
set -euo pipefail
test -s "$1"
bash task_support/run.sh baseline
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
cmake -S . -B "$build/lib" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SHARED=OFF -DBUILD_STATIC=ON -DWITH_UNIT_TESTS=OFF
cmake --build "$build/lib" -j 5
lib=$(find "$build/lib" -name 'libxmp.a' -type f -print -quit)
test -n "$lib"
cc -std=c11 -Iinclude "$1" "$lib" -lm -o "$build/probe"
"$build/probe" | tee "$build/output"
grep -Fx TASK_TARGET_OK "$build/output"
