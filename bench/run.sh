#!/usr/bin/env bash
# Build box2d (Release, no samples/tests) and run the warehouse sensor replay.
# usage: bench/run.sh [zonesX zonesY parcels carts steps seed]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${BUILD_DIR:-$ROOT/build-bench}"
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DBOX2D_SAMPLES=OFF -DBOX2D_UNIT_TESTS=OFF \
	-DBOX2D_BENCHMARKS=OFF -DBOX2D_VALIDATE=OFF >/dev/null
cmake --build "$BUILD" --target box2d -j 4 >/dev/null
cc -O2 -std=c17 -I"$ROOT/include" "$ROOT/bench/sensor_field.c" "$BUILD/src/libbox2d.a" -lm -o "$BUILD/sensor_field"
"$BUILD/sensor_field" "$@"
