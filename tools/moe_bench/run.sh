#!/usr/bin/env bash
# Build the CPU-only ggml library and run the MoE FFN micro benchmark.
# usage: tools/moe_bench/run.sh [threads] [reps]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="${BUILD_DIR:-$ROOT/build-bench}"
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
      -DGGML_METAL=OFF -DGGML_BLAS=OFF -DGGML_OPENMP=OFF >/dev/null
cmake --build "$BUILD" -j "${JOBS:-4}" >/dev/null
LIBS=("$BUILD/src/libggml.a" "$BUILD/src/libggml-cpu.a" "$BUILD/src/libggml-base.a")
cc -O2 -I"$ROOT/include" "$ROOT/tools/moe_bench/moe_bench.c" "${LIBS[@]}" -lc++ -lm -framework Accelerate -o "$BUILD/moe_bench"
"$BUILD/moe_bench" "${1:-1}" "${2:-3}"
