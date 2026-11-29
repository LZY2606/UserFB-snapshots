#!/bin/bash
set -euo pipefail
test "$(uname -s)" = Darwin
mkdir -p .task-build
cmake -S . -B .task-build/lib -DCMAKE_BUILD_TYPE=Release -DARIBCC_BUILD_TESTS=OFF -DARIBCC_USE_FREETYPE=OFF -DARIBCC_USE_FONTCONFIG=OFF -DARIBCC_USE_CORETEXT=ON
cmake --build .task-build/lib --clean-first -j 4
task_cxxflags=(-std=c++17 -I. -Iinclude -I.task-build/lib/include -Isrc -Ivendor/lodepng -Itask_support)
if [[ "$mode" == target ]]; then
  for f in src/decoder/bitmap_decoder.hpp src/decoder/bitmap_decoder.cpp src/renderer/bitmap_renderer.hpp src/renderer/bitmap_renderer.cpp; do test -s "$f"; done
  c++ "${task_cxxflags[@]}" -include src/decoder/bitmap_decoder.hpp -include src/renderer/bitmap_renderer.hpp -c src/decoder/bitmap_decoder.cpp -o .task-build/bitmap_decoder.o
  c++ "${task_cxxflags[@]}" -include src/decoder/bitmap_decoder.hpp -include src/renderer/bitmap_renderer.hpp -c src/renderer/bitmap_renderer.cpp -o .task-build/bitmap_renderer.o
fi
c++ "${task_cxxflags[@]}" -c vendor/lodepng/lodepng.cpp -o .task-build/lodepng.o
ar rcs .task-build/lib/libaribcaption.a .task-build/lodepng.o
task_libs=(.task-build/lib/libaribcaption.a -framework CoreText -framework CoreGraphics -framework CoreFoundation)
if [[ "$mode" == target ]]; then
  task_libs=(.task-build/bitmap_decoder.o .task-build/bitmap_renderer.o "${task_libs[@]}")
fi
if [[ "$mode" == baseline ]]; then
  c++ "${task_cxxflags[@]}" task_support/baseline.cpp "${task_libs[@]}" -o .task-build/baseline
fi
