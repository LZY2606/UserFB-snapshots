#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/texture_topology.cpp; fi
mkdir -p .task-build
if [[ -s src/lib/texture_topology.cpp ]]; then
 test -s src/include/texture_topology.hpp
 c++ -std=c++17 -O1 -I. -Isrc/include -include src/include/texture_topology.hpp -c src/lib/texture_topology.cpp -o .task-build/topology.o
 c++ -std=c++17 -O1 -I. -Isrc/include task_support/baseline.cpp src/lib/wfc.cpp src/lib/wave.cpp src/lib/propagator.cpp .task-build/topology.o -o .task-build/baseline
else
 c++ -std=c++17 -O1 -I. -Isrc/include task_support/baseline.cpp src/lib/wfc.cpp src/lib/wave.cpp src/lib/propagator.cpp -o .task-build/baseline
fi
if [[ $mode == target ]]; then
 test -s src/include/texture_topology.hpp
 test -s src/lib/texture_topology.cpp
 test -s examples/texture_topology.cpp
 c++ -std=c++17 -O1 -I. -Isrc/include -include src/include/texture_topology.hpp -c src/lib/texture_topology.cpp -o .task-build/topology.o
 topology_build=$(mktemp -d .task-build/cmake.XXXXXX)
 cmake -S . -B "$topology_build" -DCMAKE_BUILD_TYPE=Release > "$topology_build/configure.log" 2>&1 || { tail -n 30 "$topology_build/configure.log"; exit 1; }
 cmake --build "$topology_build" --target fastwfc_static --parallel 2 > "$topology_build/build.log" 2>&1 || { tail -n 30 "$topology_build/build.log"; exit 1; }
 test -s "$topology_build/lib/libfastwfc_static.a"
 c++ -std=c++17 -O1 -I. -Isrc/include -include src/include/texture_topology.hpp task_support/api_probe.cpp "$topology_build/lib/libfastwfc_static.a" -o .task-build/api_probe
 .task-build/api_probe
 c++ -std=c++17 -O1 -I. -Isrc/include -include src/include/texture_topology.hpp examples/texture_topology.cpp "$topology_build/lib/libfastwfc_static.a" -o .task-build/example
 example_dir=$(mktemp -d .task-build/example.XXXXXX)
 .task-build/example "$example_dir"
 test -s "$example_dir/texture.ppm"
 test -s "$example_dir/stats.txt"
 c++ -std=c++17 -O1 task_support/check_ppm.cpp -o .task-build/check_ppm
 .task-build/check_ppm "$example_dir/texture.ppm"
fi
if [[ $mode == target ]]; then
  c++ -std=c++17 -O1 -I. -Isrc/include -include src/include/texture_topology.hpp tests/texture_topology.cpp task_support/driver.c "$topology_build/lib/libfastwfc_static.a" -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in pixels winding search; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
