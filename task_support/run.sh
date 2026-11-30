#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/regression.c; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s source/plutovg-gradient-colors.c
  cc -std=c11 -Iinclude -Isource -I. task_support/fixed-consumer.c source/plutovg-blend.c source/plutovg-canvas.c source/plutovg-font.c source/plutovg-ft-math.c source/plutovg-ft-raster.c source/plutovg-ft-stroker.c source/plutovg-matrix.c source/plutovg-paint.c source/plutovg-path.c source/plutovg-rasterize.c source/plutovg-surface.c source/plutovg-gradient-colors.c -lm -o .task-build/fixed-consumer
  .task-build/fixed-consumer
  cc -std=c11 -Iinclude -Isource -I. task_support/driver.c task_support/regression.c source/plutovg-blend.c source/plutovg-canvas.c source/plutovg-font.c source/plutovg-ft-math.c source/plutovg-ft-raster.c source/plutovg-ft-stroker.c source/plutovg-matrix.c source/plutovg-paint.c source/plutovg-path.c source/plutovg-rasterize.c source/plutovg-surface.c source/plutovg-gradient-colors.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in paletteArcs paletteAlpha paletteCompatibility; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
cc -std=c11 -Iinclude -Isource -I. task_support/baseline.c source/plutovg-blend.c source/plutovg-canvas.c source/plutovg-font.c source/plutovg-ft-math.c source/plutovg-ft-raster.c source/plutovg-ft-stroker.c source/plutovg-matrix.c source/plutovg-paint.c source/plutovg-path.c source/plutovg-rasterize.c source/plutovg-surface.c -lm -o .task-build/baseline
.task-build/baseline
