#!/bin/bash
set -euo pipefail
mkdir -p .task-build
cmake -S . -B .task-build/libbuild -DBUILD_SHARED_LIBS=OFF -DUSE_OMP=OFF -DCMAKE_DISABLE_FIND_PACKAGE_OpenMP=TRUE -DVIDSTAB_LPSOLVER=builtin -DCMAKE_BUILD_TYPE=Release
cmake --build .task-build/libbuild --clean-first -j2
cc -std=c99 -DVIDSTAB_STATIC_DEFINE -I. -Isrc -I.task-build/libbuild task_support/baseline.c .task-build/libbuild/libvidstab.a -lm -o .task-build/baseline
