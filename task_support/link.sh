#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
for file in tests/vad_reference.h tests/vad_reference.c tests/vad_contract.c; do test -s "$file"; done
flags=(-std=c99 -O2 -I. -Iamrwbenc/inc -Icommon/include -DTASK_VAD_TEST -include task_support/vad_trace.h -include tests/vad_reference.h)
cc "${flags[@]}" -c tests/vad_reference.c -o .task-build/reference.o
cc "${flags[@]}" task_support/driver.c tests/vad_contract.c .task-build/reference.o .task-build/libamr.a -lm -o .task-build/target
cc "${flags[@]}" task_support/binding.c .task-build/reference.o .task-build/libamr.a -lm -o .task-build/binding
.task-build/binding
