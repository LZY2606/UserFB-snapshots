#!/bin/bash
set -euo pipefail
mode=${1:-baseline}
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s src/src_halfband.c
  test -s src/src_halfband.h
  test -s src/src_decimate.c
fi
cmake -S . -B .task-build/core -G 'Unix Makefiles' -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF -DLIBSAMPLERATE_EXAMPLES=OFF -DLIBSAMPLERATE_INSTALL=OFF -DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON > .task-build/configure.log 2>&1
cmake --build .task-build/core --clean-first -j 4 > .task-build/build.log 2>&1
if [[ $mode == target ]]; then
  test -s .task-build/core/src/CMakeFiles/samplerate.dir/src_halfband.c.o
  test -s .task-build/core/src/CMakeFiles/samplerate.dir/src_decimate.c.o
fi
cc -std=c99 -O2 -Iinclude task_support/baseline.c .task-build/core/src/libsamplerate.a -lm -o .task-build/baseline
