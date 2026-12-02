#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s examples/mpeg2_demo.cpp
mkdir -p .task-build
production=$(find src -name '*.cpp' -type f | sort)
c++ -std=c++17 -O2 -Isrc -Isrc/decoder examples/mpeg2_demo.cpp $production -o .task-build/demo
rm -f .task-build/mpeg2-decoded.yuv
.task-build/demo > .task-build/demo.log
cat .task-build/demo.log
grep -qx 'MPEG2_DEMO frames=10 size=64x48 PIXELS_OK' .task-build/demo.log
test "$(wc -c < .task-build/mpeg2-decoded.yuv | tr -d ' ')" = 46080
