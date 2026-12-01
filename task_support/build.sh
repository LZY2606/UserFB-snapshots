#!/bin/bash
set -euo pipefail
rm -rf .task-build
mkdir -p .task-build
objects=()
for source in SkeletalAnimation/*.cpp; do
 object=.task-build/$(basename "$source" .cpp).o
 c++ -std=c++17 -O0 -include cstring -I. -Ivendor/glm -c "$source" -o "$object"
 objects+=("$object")
done
ar rcs .task-build/libsa.a "${objects[@]}"
c++ -std=c++17 -O0 -include cstring -I. -Ivendor/glm task_support/baseline.cpp .task-build/libsa.a -o .task-build/baseline
