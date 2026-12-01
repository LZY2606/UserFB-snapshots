#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
c++ -std=c++11 -DXVC_HIGH_BITDEPTH=1 -Isrc task_support/api_consumer.cc .task-build/cmake/src/libxvcdec.a -pthread -o .task-build/api_consumer
.task-build/api_consumer
test -s examples/range_preview.cc
c++ -std=c++11 -DXVC_HIGH_BITDEPTH=1 -Isrc -I. examples/range_preview.cc .task-build/cmake/src/libxvcdec.a .task-build/cmake/src/libxvcenc.a -pthread -o .task-build/range_preview
rm -f .task-build/range-preview.xvc .task-build/range-preview.yuv .task-build/range_example.log
.task-build/range_preview .task-build > .task-build/range_example.log
cat .task-build/range_example.log
grep -qx 'RANGE_PREVIEW frames=3 PASS' .task-build/range_example.log
test -s .task-build/range-preview.xvc
test "$(wc -c < .task-build/range-preview.yuv)" -eq 13824
