#!/bin/bash
set -euo pipefail
# Only this entry's own generated build products are cleaned.
rm -rf .task-build
mkdir -p .task-build
objects=()
for file in ik/src/*.c ik/src/solver/base/*.c ik/src/solver/FABRIK/*.c ik/src/solver/MSS/*.c ik/src/solver/ONE_BONE/*.c ik/src/solver/TWO_BONE/*.c task_support/generated/build_info.c; do
 obj=.task-build/$(echo "$file" | tr / _).o
 cc -std=c11 -O1 -DIK_BUILDING -Itask_support/generated -Iik/include/public -Iik/include/private -c "$file" -o "$obj"
 objects+=("$obj")
done
ar rcs .task-build/libik.a "${objects[@]}"
cc -std=c11 -O1 -Itask_support/generated -Iik/include/public -Iik/include/private task_support/baseline.c .task-build/libik.a -lm -o .task-build/baseline
