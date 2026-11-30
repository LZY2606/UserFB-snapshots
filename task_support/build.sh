#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build
objects=()
for file in source/*.cc; do
 obj=.task-build/$(basename "${file%.cc}").o
 c++ -std=c++14 -O2 -Isource -pthread -c "$file" -o "$obj"
 objects+=("$obj")
done
ar rcs .task-build/libzita.a "${objects[@]}"
