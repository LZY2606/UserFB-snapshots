#!/bin/bash
set -euo pipefail
mkdir -p .task-build
cmake -S . -B .task-build/faad -DBUILD_SHARED_LIBS=OFF -DFAAD_BUILD_CLI=OFF > .task-build/configure.log 2>&1
cmake --build .task-build/faad --target faad --clean-first -j4 > .task-build/build.log 2>&1
cc -std=c99 -O2 -DHAVE_STDINT_H=1 -DHAVE_INTTYPES_H=1 -DHAVE_STRING_H=1 -Iinclude -Ilibfaad task_support/baseline.c .task-build/faad/libfaad.a -lm -o .task-build/baseline
