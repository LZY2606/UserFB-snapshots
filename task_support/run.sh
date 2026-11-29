#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/wave.cpp; fi
mkdir -p .task-build
c++ -std=c++17 -O1 -I. task_support/baseline.cpp src/TriangleDrawer.cpp src/LineDrawer.cpp src/Graphics3D.cpp src/Triangle.cpp src/ClipSpace.cpp src/ImageData.cpp -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s src/WaveStack.h
test -s src/WaveStack.cpp
test -s examples/wave.cpp
c++ -std=c++17 -O1 -I. -include src/WaveStack.h task_support/api_consumer.cpp src/WaveStack.cpp src/TriangleDrawer.cpp src/LineDrawer.cpp src/Graphics3D.cpp src/Triangle.cpp src/ClipSpace.cpp src/ImageData.cpp -o .task-build/api
.task-build/api
c++ -std=c++17 -O1 -I. -include src/WaveStack.h tests/wave.cpp task_support/driver.c src/WaveStack.cpp src/TriangleDrawer.cpp src/LineDrawer.cpp src/Graphics3D.cpp src/Triangle.cpp src/ClipSpace.cpp src/ImageData.cpp -o .task-build/target
c++ -std=c++17 -O1 -I. -include src/WaveStack.h examples/wave.cpp src/WaveStack.cpp src/TriangleDrawer.cpp src/LineDrawer.cpp src/Graphics3D.cpp src/Triangle.cpp src/ClipSpace.cpp src/ImageData.cpp -o .task-build/example
c++ -std=c++17 -O1 task_support/check_ppm.cpp -o .task-build/check_ppm
mkdir -p .task-build/images
rm -f .task-build/images/aperture.ppm .task-build/images/propagated.ppm
.task-build/example .task-build/images
.task-build/check_ppm .task-build/images/aperture.ppm .task-build/images/propagated.ppm
  output_log=$(mktemp 2>/dev/null || mktemp .task-build/target-output.XXXXXX)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in propagation screens render; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
