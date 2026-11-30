#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build
objects=()
for source in libfaac/*.c; do
  [[ $source == libfaac/quantize_sse.c ]] && continue
  obj=".task-build/$(basename "$source" .c).o"
  cc -std=c11 -O2 -include task_support/config.h -Iinclude -Ilibfaac -c "$source" -o "$obj"
  objects+=("$obj")
done
ar rcs .task-build/libfaac.a "${objects[@]}"
