#!/usr/bin/env bash
# Builds libtcmalloc (full, with heap sampling) and runs the heap sample demo.
#   examples/run_heap_sample_demo.sh [workload-seed]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${BUILD_DIR:-$ROOT/examples/build}"
JOBS="${JOBS:-2}"

mkdir -p "$BUILD"
if [ ! -f "$BUILD/CMakeCache.txt" ]; then
  cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    -DGPERFTOOLS_BUILD_HEAP_PROFILER=ON -DGPERFTOOLS_BUILD_HEAP_CHECKER=OFF \
    -DGPERFTOOLS_BUILD_CPU_PROFILER=OFF >"$BUILD/cmake.log" 2>&1
fi
cmake --build "$BUILD" --target tcmalloc -j "$JOBS" >"$BUILD/build.log" 2>&1

EXTRA=()
[ "$(uname)" = "Linux" ] && EXTRA=(-rdynamic -ldl)
c++ -O2 -std=c++17 -fno-omit-frame-pointer -I"$ROOT/src" -I"$BUILD" \
  "$ROOT/examples/heap_sample_demo.cc" -L"$BUILD" -ltcmalloc \
  -Wl,-rpath,"$BUILD" ${EXTRA[@]+"${EXTRA[@]}"} -o "$BUILD/heap_sample_demo"

# Frame-pointer unwinding: the default unwinder re-enters malloc on macOS.
export TCMALLOC_STACKTRACE_METHOD="${TCMALLOC_STACKTRACE_METHOD:-generic_fp}"
export TCMALLOC_SAMPLE_PARAMETER="${TCMALLOC_SAMPLE_PARAMETER:-65536}"
"$BUILD/heap_sample_demo" "${1:-1}"
