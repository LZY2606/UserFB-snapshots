#!/bin/bash
set -euo pipefail
mkdir -p .task-build/obj
for source in src/core/*.c src/helpers/*.c src/it/*.c; do
  object=".task-build/obj/$(basename "$(dirname "$source")")_$(basename "$source" .c).o"
  "${CC:-cc}" -std=c99 -O2 -DDUMB_DECLARE_DEPRECATED -D_FILE_OFFSET_BITS=64 -Iinclude -c "$source" -o "$object"
done
ar rcs .task-build/libdumb.a .task-build/obj/*.o
"${CC:-cc}" -std=c99 -O2 -Iinclude -Itask_support task_support/baseline.c .task-build/libdumb.a -lm -o .task-build/baseline
