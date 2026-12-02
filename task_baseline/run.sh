#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode="${1:-baseline}"
case "$mode" in
  baseline) driver='task_baseline/baseline.cpp' ;;
  target)
    driver='tests/projective_mtsdf.cpp'
    if [[ ! -s "$driver" ]]; then printf '缺少非空回归入口 %s\n' "$driver" >&2; exit 64; fi
    if [[ ! -s core/projective-mtsdf.cpp ]]; then printf '缺少生产实现 core/projective-mtsdf.cpp\n' >&2; exit 65; fi ;;
  *) printf 'usage: %s baseline|target\n' "$0" >&2; exit 64 ;;
esac
sources=("$driver")
if [[ "$mode" == target ]]; then sources+=('core/projective-mtsdf.cpp'); fi
build=$(mktemp -d "${TMPDIR:-/tmp}/task-build.XXXXXX")
trap 'rm -rf "$build"' EXIT
c++ "${sources[@]}" -std=c++17 -O2 -DMSDFGEN_PUBLIC= -I. core/Contour.cpp core/DistanceMapping.cpp core/EdgeHolder.cpp core/MSDFErrorCorrection.cpp core/Projection.cpp core/Scanline.cpp core/Shape.cpp core/contour-combiners.cpp core/convergent-curve-ordering.cpp core/edge-coloring.cpp core/edge-segments.cpp core/edge-selectors.cpp core/equation-solver.cpp core/export-svg.cpp core/msdf-error-correction.cpp core/msdfgen.cpp core/rasterization.cpp core/render-sdf.cpp core/save-bmp.cpp core/save-fl32.cpp core/save-rgba.cpp core/save-tiff.cpp core/sdf-error-estimation.cpp core/shape-description.cpp -o "$build/check"
"$build/check"
