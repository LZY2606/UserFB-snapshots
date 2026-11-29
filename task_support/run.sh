#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s checks/glint.cpp; fi
mkdir -p .task-build
c++ -std=c++20 -O1 -I. -Irasterizer -Iexternal task_support/baseline.cpp rasterizer/renderer.cpp rasterizer/texture.cpp rasterizer/math/utility.cpp external/stb_image/stb_impl.cpp -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s rasterizer/glint.h
test -s rasterizer/glint.cpp
test -s rasterizer/glint_material.h
test -s rasterizer/glint_material.cpp
test -s examples/glint.cpp
c++ -std=c++20 -O1 -I. -Irasterizer -Iexternal -include rasterizer/glint.h -include rasterizer/glint_material.h task_support/api_consumer.cpp rasterizer/glint.cpp rasterizer/glint_material.cpp rasterizer/renderer.cpp rasterizer/texture.cpp rasterizer/math/utility.cpp external/stb_image/stb_impl.cpp -o .task-build/api
.task-build/api
c++ -std=c++20 -O1 -I. -Irasterizer -Iexternal -include rasterizer/glint.h -include rasterizer/glint_material.h checks/glint.cpp task_support/driver.c rasterizer/glint.cpp rasterizer/glint_material.cpp rasterizer/renderer.cpp rasterizer/texture.cpp rasterizer/math/utility.cpp external/stb_image/stb_impl.cpp -o .task-build/target
c++ -std=c++20 -O1 -I. -Irasterizer -Iexternal -include rasterizer/glint.h -include rasterizer/glint_material.h examples/glint.cpp rasterizer/glint.cpp rasterizer/glint_material.cpp rasterizer/renderer.cpp rasterizer/texture.cpp rasterizer/math/utility.cpp external/stb_image/stb_impl.cpp -o .task-build/example
c++ -std=c++20 -O1 task_support/check_ppm.cpp -o .task-build/check_ppm
mkdir -p .task-build/images
rm -f .task-build/images/narrow.ppm .task-build/images/wide.ppm
.task-build/example .task-build/images
.task-build/check_ppm .task-build/images/narrow.ppm .task-build/images/wide.ppm
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in density footprint material; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
