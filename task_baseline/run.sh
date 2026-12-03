#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode="${1:-baseline}"
case "$mode" in
  baseline) driver='task_baseline/baseline.cpp' ;;
  target)
    driver='tests/shader_varying_pack.cpp'
    if [[ ! -s "$driver" ]]; then printf '缺少非空回归入口 %s\n' "$driver" >&2; exit 64; fi
    if [[ ! -s hlslang/GLSLCodeGen/varyingPack.cpp ]]; then printf '缺少生产实现 hlslang/GLSLCodeGen/varyingPack.cpp\n' >&2; exit 65; fi ;;
  *) printf 'usage: %s baseline|target\n' "$0" >&2; exit 64 ;;
esac
sources=("$driver")
if [[ "$mode" == target ]]; then sources+=('hlslang/GLSLCodeGen/varyingPack.cpp'); fi
build=$(mktemp -d "${TMPDIR:-/tmp}/task-build.XXXXXX")
trap 'rm -rf "$build"' EXIT
c++ "${sources[@]}" -std=c++14 -O0 -pthread -I. -Iinclude -Ihlslang -Ihlslang/MachineIndependent -Ihlslang/OSDependent/"$(if [[ $(uname -s) == Darwin ]]; then echo Mac; else echo Linux; fi)" hlslang/GLSLCodeGen/glsl*.cpp hlslang/GLSLCodeGen/hlsl*.cpp hlslang/GLSLCodeGen/propagateMutable.cpp hlslang/GLSLCodeGen/typeSamplers.cpp hlslang/MachineIndependent/*.cpp hlslang/MachineIndependent/preprocessor/*.cpp hlslang/OSDependent/"$(if [[ $(uname -s) == Darwin ]]; then echo Mac; else echo Linux; fi)"/ossource.cpp -o "$build/check"
"$build/check"
