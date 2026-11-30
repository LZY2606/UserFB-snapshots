#!/bin/bash
set -euo pipefail
mkdir -p .task-build
sources=()
while IFS= read -r file; do sources+=("$file"); done < <(find source -name '*.cpp' ! -name main.cpp | LC_ALL=C sort)
[[ ${#sources[@]} -ge 10 ]]
common=(-std=c++20 -O0 -pthread -I. -Ilib/glm -Ilib/nlohmann)
if [[ ${1:-baseline} == baseline ]]; then
 c++ "${common[@]}" "${sources[@]}" task_support/baseline.cpp -o .task-build/baseline
else
 for f in source/material/layer-operator.hpp source/material/layer-operator.cpp source/material/layered.hpp source/material/layered.cpp examples/layered.cpp; do test -s "$f"; done
 forced=(-include source/material/layer-operator.hpp -include source/material/layered.hpp)
 object_dir=$(mktemp -d "$PWD/.task-build/objects.XXXXXX")
 objects=()
 for file in "${sources[@]}"; do
  object="$object_dir/${file//\//_}.o"
  c++ "${common[@]}" "${forced[@]}" -c "$file" -o "$object"
  objects+=("$object")
 done
 c++ -x c++ -std=c++20 -I. -c task_support/driver.c -o .task-build/driver.o
 c++ "${common[@]}" "${forced[@]}" "${objects[@]}" task_support/api_consumer.cpp -o .task-build/api_consumer
 .task-build/api_consumer
 c++ "${common[@]}" "${forced[@]}" "${objects[@]}" task_tests/layered.cpp .task-build/driver.o -o .task-build/target
 c++ "${common[@]}" "${forced[@]}" "${objects[@]}" examples/layered.cpp -o .task-build/example
 mkdir -p .task-build/output
 rm -f .task-build/output/layers.ppm .task-build/output/layers.csv
 .task-build/example .task-build/output
 test -s .task-build/output/layers.ppm
 test -s .task-build/output/layers.csv
fi
