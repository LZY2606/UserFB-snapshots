#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode="${1:-baseline}"
case "$mode" in
  baseline) driver='task_baseline/baseline.cpp' ;;
  target)
    driver='tests/pose_triangulation.cpp'
    if [[ ! -s "$driver" ]]; then printf '缺少非空回归入口 %s\n' "$driver" >&2; exit 64; fi
    if [[ ! -s pose_triangulation.cc ]]; then printf '缺少生产实现 pose_triangulation.cc\n' >&2; exit 65; fi ;;
  *) printf 'usage: %s baseline|target\n' "$0" >&2; exit 64 ;;
esac
sources=("$driver")
if [[ "$mode" == target ]]; then sources+=('pose_triangulation.cc'); fi
build=$(mktemp -d "${TMPDIR:-/tmp}/task-build.XXXXXX")
trap 'rm -rf "$build"' EXIT
c++ "${sources[@]}" -std=c++17 -O2 -I. tiny_obj_loader.cc -o "$build/check"
"$build/check"
