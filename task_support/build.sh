#!/bin/sh
set -eu
mkdir -p .task-build
rm -f .task-build/*.o .task-build/libdiehard.a
flags="-std=c++20 -pthread -DNDEBUG -DDIEHARD_SCALABLE=0 -DDIEHARD_DIEHARDER=0 -DDIEHARD_GUARDED_LARGE=${DIEHARD_GUARDED_LARGE:-0}"
includes='-Isrc -Isrc/include -Isrc/include/layers -Isrc/include/util -Isrc/include/math -Isrc/include/static -Isrc/include/rng -Ivendor/Heap-Layers -Ivendor/printf'
for file in src/source/libdieharder.cpp src/source/guard*.cpp; do
 [ -f "$file" ] || continue
 name=$(basename "$file" .cpp)
 c++ $flags $includes -c "$file" -o ".task-build/$name.o"
done
ar rcs .task-build/libdiehard.a .task-build/*.o
