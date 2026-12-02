#!/usr/bin/env bash
set -euo pipefail
path=task_support/tracker_tempo_test.c
if [[ "$1" == target ]]; then
  if [[ ! -s "$path" ]]; then
    echo "missing target regression: $path" >&2
    exit 2
  fi
  bash task_support/verify.sh "$path"
  exit
fi
if [[ "$1" != baseline ]]; then
  exit 2
fi
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
cmake -S . -B "$build/lib" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SHARED=OFF -DBUILD_STATIC=ON -DWITH_UNIT_TESTS=OFF
cmake --build "$build/lib" -j 5
lib=$(find "$build/lib" -name 'libxmp.a' -type f -print -quit)
test -n "$lib"
cc -std=c11 -Iinclude task_support/base.c "$lib" -lm -o "$build/probe"
"$build/probe"
