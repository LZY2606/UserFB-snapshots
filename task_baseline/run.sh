#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode="${1:-baseline}"
case "$mode" in
  baseline) driver='task_baseline/baseline.c' ;;
  target)
    driver='tests/cyclic_spin_camera.c'
    if [[ ! -s "$driver" ]]; then printf '缺少非空回归入口 %s\n' "$driver" >&2; exit 64; fi
    if [[ ! -s gemsiii/cyclic_spin_camera.c ]]; then printf '缺少生产实现 gemsiii/cyclic_spin_camera.c\n' >&2; exit 65; fi ;;
  *) printf 'usage: %s baseline|target\n' "$0" >&2; exit 64 ;;
esac
sources=("$driver")
if [[ "$mode" == target ]]; then sources+=('gemsiii/cyclic_spin_camera.c'); fi
build=$(mktemp -d "${TMPDIR:-/tmp}/task-build.XXXXXX")
trap 'rm -rf "$build"' EXIT
cc "${sources[@]}" -std=gnu11 -O2 -Wno-deprecated-non-prototype -Igemsiv/euler_angle gemsiii/quatspin.c gemsiv/euler_angle/EulerAngles.c -lm -o "$build/check"
"$build/check"
