#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/regression.cpp; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s core/glyph-mipmap.cpp
  c++ -std=c++17 -DMSDFGEN_PUBLIC= -I. task_support/fixed-consumer.cpp core/Contour.cpp core/DistanceMapping.cpp core/EdgeHolder.cpp core/MSDFErrorCorrection.cpp core/Projection.cpp core/Scanline.cpp core/Shape.cpp core/contour-combiners.cpp core/convergent-curve-ordering.cpp core/edge-coloring.cpp core/edge-segments.cpp core/edge-selectors.cpp core/equation-solver.cpp core/export-svg.cpp core/msdf-error-correction.cpp core/msdfgen.cpp core/rasterization.cpp core/render-sdf.cpp core/save-bmp.cpp core/save-fl32.cpp core/save-rgba.cpp core/save-tiff.cpp core/sdf-error-estimation.cpp core/shape-description.cpp core/glyph-mipmap.cpp -lm -o .task-build/fixed-consumer
  .task-build/fixed-consumer
  c++ -std=c++17 -DMSDFGEN_PUBLIC= -I. task_support/driver.c task_support/regression.cpp core/Contour.cpp core/DistanceMapping.cpp core/EdgeHolder.cpp core/MSDFErrorCorrection.cpp core/Projection.cpp core/Scanline.cpp core/Shape.cpp core/contour-combiners.cpp core/convergent-curve-ordering.cpp core/edge-coloring.cpp core/edge-segments.cpp core/edge-selectors.cpp core/equation-solver.cpp core/export-svg.cpp core/msdf-error-correction.cpp core/msdfgen.cpp core/rasterization.cpp core/render-sdf.cpp core/save-bmp.cpp core/save-fl32.cpp core/save-rgba.cpp core/save-tiff.cpp core/sdf-error-estimation.cpp core/shape-description.cpp core/glyph-mipmap.cpp -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in mipCoverage mipPlacement mipPreview; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
c++ -std=c++17 -DMSDFGEN_PUBLIC= -I. task_support/baseline.cpp core/Contour.cpp core/DistanceMapping.cpp core/EdgeHolder.cpp core/MSDFErrorCorrection.cpp core/Projection.cpp core/Scanline.cpp core/Shape.cpp core/contour-combiners.cpp core/convergent-curve-ordering.cpp core/edge-coloring.cpp core/edge-segments.cpp core/edge-selectors.cpp core/equation-solver.cpp core/export-svg.cpp core/msdf-error-correction.cpp core/msdfgen.cpp core/rasterization.cpp core/render-sdf.cpp core/save-bmp.cpp core/save-fl32.cpp core/save-rgba.cpp core/save-tiff.cpp core/sdf-error-estimation.cpp core/shape-description.cpp -lm -o .task-build/baseline
.task-build/baseline
