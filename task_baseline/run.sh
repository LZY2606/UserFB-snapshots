#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode="${1:-baseline}"
case "$mode" in
  baseline) driver='task_baseline/baseline.c' ;;
  target)
    driver='tests/curved_glyph_ribbon.c'
    if [[ ! -s "$driver" ]]; then printf '缺少非空回归入口 %s\n' "$driver" >&2; exit 64; fi
    if [[ ! -s src/fons_curved_ribbon.c ]]; then printf '缺少生产实现 src/fons_curved_ribbon.c\n' >&2; exit 65; fi ;;
  *) printf 'usage: %s baseline|target\n' "$0" >&2; exit 64 ;;
esac
sources=("$driver")
if [[ "$mode" == target ]]; then sources+=('src/fons_curved_ribbon.c'); fi
build=$(mktemp -d "${TMPDIR:-/tmp}/task-build.XXXXXX")
trap 'rm -rf "$build"' EXIT
cc "${sources[@]}" -std=c11 -O2 -Isrc -lm -o "$build/check"
"$build/check"
