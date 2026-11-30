#!/bin/bash
set -euo pipefail
mkdir -p .task-build
sources=()
while IFS= read -r file; do sources+=("$file"); done < <(find src -name '*.cpp' ! -name main.cpp | LC_ALL=C sort)
[[ ${#sources[@]} -ge 7 ]]
sources+=(lib/lodepng/lodepng.cpp lib/tiny_obj_loader/tiny_obj_loader.cc)
common=(-std=c++11 -O0 -Wno-narrowing -I.)
cc -std=c99 -c lib/rand48/rand48.c -o .task-build/rand48.o
if [[ ${1:-baseline} == baseline ]]; then
 c++ "${common[@]}" "${sources[@]}" .task-build/rand48.o task_support/baseline.cpp -o .task-build/baseline
else
 for file in src/markov_medium.h src/markov_medium.cpp src/markov_transport.h src/markov_transport.cpp examples/markov.cpp; do test -s "$file"; done
 forced=(-include src/markov_medium.h -include src/markov_transport.h)
 object_dir=$(mktemp -d "$PWD/.task-build/objects.XXXXXX")
 objects=(.task-build/rand48.o)
 for file in "${sources[@]}"; do
  object="$object_dir/${file//\//_}.o"
  c++ "${common[@]}" "${forced[@]}" -c "$file" -o "$object"
  objects+=("$object")
 done
 c++ -x c++ -std=c++11 -I. -c task_support/driver.c -o .task-build/driver.o
 c++ "${common[@]}" "${forced[@]}" "${objects[@]}" task_support/api_consumer.cpp -o .task-build/api_consumer
 .task-build/api_consumer
 c++ "${common[@]}" "${forced[@]}" "${objects[@]}" task_tests/markov.cpp .task-build/driver.o -o .task-build/target
 c++ "${common[@]}" "${forced[@]}" "${objects[@]}" examples/markov.cpp -o .task-build/example
 mkdir -p .task-build/output
 rm -f .task-build/output/markov.png .task-build/output/markov.csv
 .task-build/example .task-build/output
 test -s .task-build/output/markov.png
 test -s .task-build/output/markov.csv
fi
