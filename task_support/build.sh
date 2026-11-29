#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:?mode}
mkdir -p .task-build
sources=(wrapper.c common/cmnMemory.c amrwbenc/src/*.c)
flags=(-std=c99 -O2 -I. -Iamrwbenc/inc -Icommon/include)
objects=()
for src in "${sources[@]}"; do
    obj=.task-build/$(basename "$src" .c).o
    if [[ $mode == target ]]; then
        cc "${flags[@]}" -DTASK_VAD_TEST -include task_support/vad_trace.h -c "$src" -o "$obj"
    else
        cc "${flags[@]}" -c "$src" -o "$obj"
    fi
    objects+=("$obj")
done
# All sources rebuilt unconditionally. ar must not retain obsolete members.
rm -f .task-build/libamr.a
ar rcs .task-build/libamr.a "${objects[@]}"
if [[ $mode == baseline ]]; then
    cc "${flags[@]}" task_support/baseline.c .task-build/libamr.a -lm -o .task-build/baseline
fi
