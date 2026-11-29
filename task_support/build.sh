#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build
rm -f .task-build/*.o .task-build/libaac.a
task_observe=
if [[ ${1:-baseline} == target ]]; then task_observe=-DTASK_TRANSIENT_TEST; fi
# Every portable production C source is compiled afresh; no external codec/cache.
# The glob is guaranteed nonempty by these fixed source checks.
test -s aacenc/src/aacenc.c
test -s aacenc/basic_op/basicop2.c
test -s common/cmnMemory.c
cc -std=c99 -O2 -fwrapv $task_observe -D__unused= -I. -Iaacenc/inc -Iaacenc/basic_op -Icommon/include \
 -c aacenc/src/*.c aacenc/basic_op/basicop2.c aacenc/basic_op/oper_32b.c common/cmnMemory.c
# Only move this invocation's generated objects; no make/cmake timestamp reuse.
for unit in aacenc/src/*.c aacenc/basic_op/basicop2.c aacenc/basic_op/oper_32b.c common/cmnMemory.c; do
 object=$(basename "$unit" .c).o
 test -s "$object"
 mv "$object" .task-build/
done
ar rcs .task-build/libaac.a .task-build/*.o
