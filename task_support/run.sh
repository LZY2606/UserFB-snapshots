#!/usr/bin/env bash
set -euo pipefail
path=task_support/compact_stream_test.c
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
cmake -S . -B "$build/lib" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_TESTING=OFF -DLIBSAMPLERATE_EXAMPLES=OFF -DBUILD_SHARED_LIBS=OFF
cmake --build "$build/lib" -j 4
cc -std=c11 -Iinclude task_support/base.c "$build/lib/src/libsamplerate.a" -lm -o "$build/probe"
"$build/probe"
