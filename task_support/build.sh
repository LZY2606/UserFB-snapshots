#!/bin/bash
set -euo pipefail
mkdir -p .task-build
compiler=${CXX:-c++}
flags=(-std=c++17 -O0 -g0 -DPOLYMESH_ENABLE_ASSERTIONS -I. -Isrc -Ivendor/clean-core/src)
"$compiler" "${flags[@]}" -c src/polymesh/Mesh.cc -o .task-build/mesh.o
"$compiler" "${flags[@]}" -c src/polymesh/assert.cc -o .task-build/assert.o
"$compiler" "${flags[@]}" -c src/polymesh/debug.cc -o .task-build/debug.o
"$compiler" "${flags[@]}" -c src/polymesh/formats/obj.cc -o .task-build/obj.o
"$compiler" "${flags[@]}" task_support/baseline.cpp .task-build/mesh.o .task-build/assert.o .task-build/debug.o .task-build/obj.o -o .task-build/baseline
