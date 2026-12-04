#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode="${1:-baseline}"
case "$mode" in
  baseline) driver='task_baseline/baseline.cpp' ;;
  target)
    driver='tests/lens_viewport_projection.cpp'
    if [[ ! -s "$driver" ]]; then printf '缺少非空回归入口 %s\n' "$driver" >&2; exit 64; fi
    if [[ ! -s glm/ext/lens_viewport_projection.cpp ]]; then printf '缺少生产实现 glm/ext/lens_viewport_projection.cpp\n' >&2; exit 65; fi ;;
  *) printf 'usage: %s baseline|target\n' "$0" >&2; exit 64 ;;
esac
sources=("$driver")
if [[ "$mode" == target ]]; then sources+=('glm/ext/lens_viewport_projection.cpp'); fi
build=$(mktemp -d "${TMPDIR:-/tmp}/task-build.XXXXXX")
trap 'rm -rf "$build"' EXIT
c++ "${sources[@]}" -std=c++17 -O2 -I. -o "$build/check"
"$build/check"
