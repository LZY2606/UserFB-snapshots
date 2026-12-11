#!/bin/sh
# Build the library and the projection demo, then run the demo scenes.
set -e
cd "$(dirname "$0")"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
CMAKE_BUILD_PARALLEL_LEVEL=${CMAKE_BUILD_PARALLEL_LEVEL:-2} cmake --build build >/dev/null
./build/projection_demo "$@"
