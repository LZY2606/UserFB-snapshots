#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode="${1:-baseline}"
case "$mode" in
  baseline) driver='task_baseline/baseline.cpp' ;;
  target)
    driver='tests/alpha_page_texture.cpp'
    if [[ ! -s "$driver" ]]; then printf '缺少非空回归入口 %s\n' "$driver" >&2; exit 64; fi
    if [[ ! -s alpha_page_texture.cpp ]]; then printf '缺少生产实现 alpha_page_texture.cpp\n' >&2; exit 65; fi ;;
  *) printf 'usage: %s baseline|target\n' "$0" >&2; exit 64 ;;
esac
sources=("$driver")
if [[ "$mode" == target ]]; then sources+=('alpha_page_texture.cpp'); fi
build=$(mktemp -d "${TMPDIR:-/tmp}/task-build.XXXXXX")
trap 'rm -rf "$build"' EXIT
c++ "${sources[@]}" -std=c++17 -O2 -fno-strict-aliasing -DSUPPORT_BC7E=0 -I. rgbcx.cpp bc7enc.cpp bc7decomp.cpp bc7decomp_ref.cpp ert.cpp rdo_bc_encoder.cpp utils.cpp lodepng.cpp -o "$build/check"
"$build/check"
