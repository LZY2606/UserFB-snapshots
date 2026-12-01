#!/bin/bash
set -euo pipefail
mode=${1:-baseline}
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s libtwolame/stream.c
  test -s libtwolame/stream.h
fi
for file in libtwolame/*.c; do
  test -s "$file"
  obj=.task-build/$(basename "${file%.c}").o
  if [[ $mode == target ]]; then
    cc -std=c99 -O1 -I. -Itask_support -Ilibtwolame -include libtwolame/stream.h -c "$file" -o "$obj"
  else
    cc -std=c99 -O1 -I. -Itask_support -Ilibtwolame -c "$file" -o "$obj"
  fi
done
rm -f .task-build/libtwolame.a
ar rcs .task-build/libtwolame.a .task-build/*.o
cc -std=c99 -O1 -Ilibtwolame task_support/baseline.c .task-build/libtwolame.a -lm -o .task-build/baseline
