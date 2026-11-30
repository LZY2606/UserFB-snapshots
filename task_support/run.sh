#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s checks/deep_shadow.cpp; fi
mkdir -p .task-build
c++ -std=c++20 -O2 -include cstdint -include limits -I. -Irasterizer rasterizer/renderer.cpp rasterizer/math/utility.cpp task_support/baseline.cpp -o .task-build/baseline
if [[ $mode == target ]]; then
  c++ -std=c++20 -O2 -include cstdint -include limits -I. -Irasterizer rasterizer/renderer.cpp rasterizer/math/utility.cpp rasterizer/deep_shadow.cpp -x c++ task_support/driver.c checks/deep_shadow.cpp -o .task-build/target
  c++ -std=c++20 -O2 -include cstdint -include limits -I. -Irasterizer rasterizer/renderer.cpp rasterizer/math/utility.cpp rasterizer/deep_shadow.cpp examples/deep_shadow.cpp -o .task-build/example
  mkdir -p .task-build/demo
  .task-build/example .task-build/demo
  test -s .task-build/demo/deep_shadow.ppm
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in events compression rendering; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
