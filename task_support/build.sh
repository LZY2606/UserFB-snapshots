#!/bin/bash
set -euo pipefail
mode=$1
mkdir -p .task-build
if [[ $mode == target ]]; then
 test -s examples/shell_orient.cpp
 test -s opennurbs_shell_orient.cpp
 test -s opennurbs_shell_integrals.cpp
 test -s opennurbs_shell_orient.h
 test -s opennurbs_shell_integrals.h
 c++ -std=c++20 -DON_COMPILING_OPENNURBS -DON_CMAKE_BUILD -I. -Iinclude -Isrc -fsyntax-only opennurbs_shell_orient.cpp
 c++ -std=c++20 -DON_COMPILING_OPENNURBS -DON_CMAKE_BUILD -I. -Iinclude -Isrc -fsyntax-only opennurbs_shell_integrals.cpp
 c++ -std=c++20 -DON_COMPILING_OPENNURBS -DON_CMAKE_BUILD -I. -Iinclude -Isrc -fsyntax-only -include opennurbs_shell_orient.h -x c++ /dev/null
 c++ -std=c++20 -DON_COMPILING_OPENNURBS -DON_CMAKE_BUILD -I. -Iinclude -Isrc -fsyntax-only -include opennurbs_shell_integrals.h -x c++ /dev/null
fi
source_key=$({
find . -maxdepth 1 -type f -print
find zlib freetype263 android_uuid -type f -print
printf '%s\n' tests/CMakeLists.txt task_support/CMakeLists.txt task_support/baseline.cpp task_support/consumer.cpp task_support/finite.h task_support/check.h
if [[ $mode == target ]]; then printf '%s\n' examples/shell_orient.cpp; fi
} | LC_ALL=C sort -u | while IFS= read -r path; do shasum -a 256 "$path"; done | shasum -a 256 | cut -d' ' -f1)
TASK_BUILD=".task-build/${mode}-${source_key}"
cmake -S task_support -B "$TASK_BUILD" -DCMAKE_BUILD_TYPE=Release -DTASK_TARGET=$([[ $mode == target ]] && echo ON || echo OFF) > .task-build/configure.log 2>&1 || { tail -30 .task-build/configure.log; exit 1; }
cmake --build "$TASK_BUILD" --target task_baseline -j 6 > .task-build/build.log 2>&1 || { tail -30 .task-build/build.log; exit 1; }
if [[ $mode == target ]]; then
 cmake --build "$TASK_BUILD" --target task_api task_example -j 6 >> .task-build/build.log 2>&1 || { tail -30 .task-build/build.log; exit 1; }
 "$TASK_BUILD/task_api"
 rm -f .task-build/example.3dm
 "$TASK_BUILD/task_example" .task-build/example.3dm
 test -s .task-build/example.3dm
fi
printf '%s\n' "$TASK_BUILD" > .task-build/current-path
