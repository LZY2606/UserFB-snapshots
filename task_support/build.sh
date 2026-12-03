#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build
for source in src/tsm/*.c src/shared/shl-htable.c external/wcwidth/wcwidth.c; do
  object=".task-build/$(basename "${source%.c}").o"
  "${CC:-cc}" -std=gnu99 -D_GNU_SOURCE -I src/tsm -I src/shared -I external -I external/wcwidth -c "$source" -o "$object"
done
"${CC:-cc}" -std=gnu99 -D_GNU_SOURCE -I src/tsm task_support/baseline.c .task-build/*.o -o .task-build/baseline
"${CC:-cc}" -std=gnu99 -D_GNU_SOURCE -I src/tsm task_support/current-gap.c .task-build/*.o -o .task-build/current-gap
