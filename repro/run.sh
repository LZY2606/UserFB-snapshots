#!/usr/bin/env bash
# Builds the library and the aggregates demo, then runs it.
# Usage: repro/run.sh [extra benchmark flags, e.g. --benchmark_format=json]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
build="${BUILD_DIR:-$root/_b}"
cmake -S "$root" -B "$build" -DBENCHMARK_ENABLE_TESTING=OFF \
  -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$build" -j"${JOBS:-2}" >/dev/null
"${CXX:-c++}" -std=c++17 -O2 -I"$root/include" "$here/aggregates_demo.cc" \
  "$build/src/libbenchmark.a" -lpthread -o "$build/aggregates_demo"
exec "$build/aggregates_demo" "$@"
