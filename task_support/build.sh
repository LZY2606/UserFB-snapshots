#!/bin/bash
set -euo pipefail
mkdir -p .task-build/objects
objects=()
for source_file in src/y262/*.c; do
  case "$source_file" in *_arm64.c) continue;; esac
  object_file=".task-build/objects/$(basename "${source_file%.c}").o"
  cc -std=c99 -O2 -DHAVE_LIBPTHREAD -Isrc/y262 -pthread -c "$source_file" -o "$object_file"
  objects+=("$object_file")
done
rm -f .task-build/liby262.a
ar rcs .task-build/liby262.a "${objects[@]}"
cc -std=c99 -O2 -Isrc/y262 task_support/baseline.c .task-build/liby262.a -pthread -lm -o .task-build/baseline
