#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/coverage.cpp; fi
mkdir -p .task-build
c++ -std=c++17 -O1 -I. -Isrc src/TriangleDrawer.cpp src/Triangle.cpp src/ClipSpace.cpp src/LineDrawer.cpp src/Graphics3D.cpp src/ImageData.cpp task_support/baseline.cpp -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s src/CoverageRender.h
test -s src/CoverageRender.cpp
test -s examples/coverage_fit.cpp
c++ -std=c++17 -O1 -I. -Isrc -include src/CoverageRender.h src/TriangleDrawer.cpp src/Triangle.cpp src/ClipSpace.cpp src/LineDrawer.cpp src/Graphics3D.cpp src/ImageData.cpp src/CoverageRender.cpp task_support/api_consumer.cpp -o .task-build/api_consumer
.task-build/api_consumer
c++ -std=c++17 -O1 -I. -Isrc -include src/CoverageRender.h src/TriangleDrawer.cpp src/Triangle.cpp src/ClipSpace.cpp src/LineDrawer.cpp src/Graphics3D.cpp src/ImageData.cpp src/CoverageRender.cpp tests/coverage.cpp task_support/driver.c -o .task-build/target
c++ -std=c++17 -O1 -I. -Isrc -include src/CoverageRender.h src/TriangleDrawer.cpp src/Triangle.cpp src/ClipSpace.cpp src/LineDrawer.cpp src/Graphics3D.cpp src/ImageData.cpp src/CoverageRender.cpp examples/coverage_fit.cpp -o .task-build/example
c++ -std=c++17 -O1 task_support/check_ppm.cpp -o .task-build/check_ppm
example_dir=$(mktemp -d)
.task-build/example "$example_dir"
.task-build/check_ppm "$example_dir/before.ppm" "$example_dir/after.ppm"
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in integral boundary snapshot; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
