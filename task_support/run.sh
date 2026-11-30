#!/usr/bin/env bash
set -euo pipefail
path=task_support/sparse_room_test.cpp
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
cc -O2 -c WDL/fft.c -o "$build/fft.o"
c++ -std=c++17 -O2 -I. task_support/convolution_base.cpp WDL/convoengine.cpp "$build/fft.o" -lm -o "$build/probe"
"$build/probe"
