#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s checks/slice_target.cpp; fi
mkdir -p .task-build
c++ -std=c++17 -O1 -Isrc src/CodeWriter.cpp src/Engine.cpp src/HLSLTokenizer.cpp src/HLSLParser.cpp src/HLSLTree.cpp src/HLSLGenerator.cpp src/GLSLGenerator.cpp task_support/baseline.cpp -o .task-build/baseline
if [[ $mode == target ]]; then
  production_sources=(src/HLSLComponentSlice.cpp)
for source_file in src/*.cpp; do
  if [[ "$source_file" != src/Main.cpp && "$source_file" != src/HLSLComponentSlice.cpp ]]; then production_sources+=("$source_file"); fi
done
test -s src/HLSLComponentSlice.h
test -s src/HLSLComponentSlice.cpp
test -s examples/output_slice.cpp
c++ -std=c++17 -O1 -Isrc -I. -include src/HLSLComponentSlice.h "${production_sources[@]}" task_support/api_consumer.cpp -o .task-build/slice-consumer
rm -f .task-build/slice.glsl .task-build/slice_exec.cpp
.task-build/slice-consumer
c++ -std=c++17 -O1 task_support/glsl_bridge.cpp -o .task-build/glsl-bridge
.task-build/glsl-bridge .task-build/slice.glsl .task-build/slice_exec.cpp
c++ -std=c++17 -O1 .task-build/slice_exec.cpp -o .task-build/slice-exec
.task-build/slice-exec
c++ -std=c++17 -O1 -Isrc -I. -include src/HLSLComponentSlice.h "${production_sources[@]}" task_support/driver.c checks/slice_target.cpp -o .task-build/target
c++ -std=c++17 -O1 -Isrc -I. -include src/HLSLComponentSlice.h "${production_sources[@]}" examples/output_slice.cpp -o .task-build/example
mkdir -p .task-build/example-output
rm -f .task-build/example-output/before.glsl .task-build/example-output/after.glsl .task-build/example-output/stats.txt
.task-build/example .task-build/example-output
test -s .task-build/example-output/before.glsl
test -s .task-build/example-output/after.glsl
test -s .task-build/example-output/stats.txt
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in valueflow calls compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
