#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/diffusion_target.cpp; fi
mkdir -p .task-build
production_sources='src/Camera.cpp src/Image.cpp src/Random.cpp src/RayTracer.cpp src/Scene.cpp src/SpatialIndex.cpp src/SurfacePoint.cpp src/Triangle.cpp src/Vector3f.cpp'
header_options=''
if [[ $mode == target ]]; then
  test -s src/SurfaceDiffusion.hpp
  test -s src/SurfaceDiffusion.cpp
  test -s src/DiffusionOperator.hpp
  test -s src/DiffusionOperator.cpp
  production_sources="$production_sources src/SurfaceDiffusion.cpp src/DiffusionOperator.cpp"
  header_options='-include src/SurfaceDiffusion.hpp -include src/DiffusionOperator.hpp'
fi
production_objects=''
for source_file in $production_sources; do
  object_file=".task-build/$(basename "$source_file" .cpp).o"
  c++ -std=c++17 -O1 -I. -Isrc $header_options -c "$source_file" -o "$object_file"
  production_objects="$production_objects $object_file"
done
c++ -std=c++17 -O1 -I. -Isrc task_support/baseline.cpp $production_objects -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s examples/diffusion_preview.cpp
c++ -std=c++17 -O1 -I. -Isrc $header_options task_support/api_consumer.cpp $production_objects -o .task-build/api_consumer
.task-build/api_consumer
c++ -std=c++17 -O1 -I. -Isrc $header_options task_support/driver.c tests/diffusion_target.cpp $production_objects -o .task-build/target
c++ -std=c++17 -O1 -I. -Isrc $header_options examples/diffusion_preview.cpp $production_objects -o .task-build/example
example_out=$(mktemp -d .task-build/diffusion.XXXXXX)
.task-build/example "$example_out"
test -s "$example_out/diffusion.ppm"
head -n 1 "$example_out/diffusion.ppm" | grep -qx P6
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in operator sampling transport; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
