#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build
flags=(-std=c++17 -O2 -Isrc/core -Isrc/third_party -I. -DSCIMESH_STB_READ_IMPL -DSCIMESH_STB_WRITE_IMPL -DSCIMESH_STB_TRUETYPE_IMPL)
objects=()
for src in src/core/*.cpp; do
  name=$(basename "$src" .cpp)
  obj=".task-build/$name.o"
  objects+=("$obj")
  if [[ ! -e "$obj" || "$src" -nt "$obj" ]] || find src/core/scimesh -type f -newer "$obj" -print -quit | grep -q .; then
    c++ "${flags[@]}" -c "$src" -o "$obj"
  fi
done
c++ "${flags[@]}" task_support/baseline.cpp "${objects[@]}" -o .task-build/baseline
c++ "${flags[@]}" examples/light_field.cpp "${objects[@]}" -o .task-build/light_field_example
