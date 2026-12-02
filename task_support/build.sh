#!/bin/bash
set -euo pipefail
mode=${1:?mode}
mkdir -p .task-build
rm -rf .task-build/objects
mkdir -p .task-build/objects
headers=()
if [[ $mode == target ]]; then
 test -s src/timeline.h
 test -s src/timeline.c
 headers=(-include src/timeline.h)
fi
for source_path in src/*.c; do
 object_path=.task-build/objects/$(basename "$source_path" .c).o
 if [[ $mode == target ]]; then
  cc -std=c99 -D_POSIX_C_SOURCE=200809L -O1 -Werror=implicit-function-declaration -Isrc -I. "${headers[@]}" -c "$source_path" -o "$object_path"
 else
  cc -std=c99 -D_POSIX_C_SOURCE=200809L -O1 -Werror=implicit-function-declaration -Isrc -I. -c "$source_path" -o "$object_path"
 fi
done
rm -f .task-build/libanim.a
ar rcs .task-build/libanim.a .task-build/objects/*.o
cc -std=c99 -D_POSIX_C_SOURCE=200809L -O1 -Isrc -I. task_support/normal.c .task-build/libanim.a -lm -o .task-build/normal
