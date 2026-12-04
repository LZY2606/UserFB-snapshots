#!/bin/bash
set -euo pipefail
mkdir -p .task-build
objects=()
while IFS= read -r source; do
 name=${source#DragonBones/src/};name=${name//\//_}
 c++ -std=c++17 -O0 -w -I. -I3rdParty -c "$source" -o ".task-build/$name.o"
 objects+=(".task-build/$name.o")
done < <(find DragonBones/src -name '*.cpp' | sort)
ar rcs .task-build/libruntime.a "${objects[@]}"
c++ -std=c++17 -O0 -w -I. -I3rdParty task_support/baseline.cpp .task-build/libruntime.a -o .task-build/baseline
