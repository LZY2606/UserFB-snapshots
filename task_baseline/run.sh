#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode="${1:-baseline}"
case "$mode" in
  baseline) driver='task_baseline/baseline.c' ;;
  target)
    driver='tests/transformed_clip.c'
    if [[ ! -s "$driver" ]]; then printf '缺少非空回归入口 %s\n' "$driver" >&2; exit 64; fi
    if [[ ! -s src/nvg_transformed_clip.c ]]; then printf '缺少生产实现 src/nvg_transformed_clip.c\n' >&2; exit 65; fi ;;
  *) printf 'usage: %s baseline|target\n' "$0" >&2; exit 64 ;;
esac
sources=("$driver")
if [[ "$mode" == target ]]; then sources+=('src/nvg_transformed_clip.c'); fi
# The shared NanoVG core references the reusable transformed-clip module;
# link it for the baseline entry too when the production implementation exists.
if [[ "$mode" == baseline && -s src/nvg_transformed_clip.c ]]; then sources+=('src/nvg_transformed_clip.c'); fi
build=$(mktemp -d "${TMPDIR:-/tmp}/task-build.XXXXXX")
trap 'rm -rf "$build"' EXIT
cc "${sources[@]}" -std=c11 -O2 -DNVG_NO_STB -Isrc src/nanovg.c -lm -o "$build/check"
"$build/check"
