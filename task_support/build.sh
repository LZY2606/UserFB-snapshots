#!/bin/bash
set -euo pipefail
mkdir -p .task-build/deps
if [[ ! -f .task-build/deps/COMPLETE ]]; then
  cmake -S vendor/freetype -B .task-build/deps/ft -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON
  cmake --build .task-build/deps/ft -j 4
  mkdir -p .task-build/deps/fri
  cp task_support/fribidi-config.h .task-build/deps/fri/fribidi-config.h
  cp task_support/fribidi-build-config.h .task-build/deps/fri/config.h
  for src in vendor/fribidi/lib/*.c; do
    cc -std=c99 -O2 -DHAVE_CONFIG_H -DFRIBIDI_BUILD -I.task-build/deps/fri -Ivendor/fribidi/lib -c "$src" -o ".task-build/deps/fri/$(basename "$src" .c).o"
  done
  ar rcs .task-build/deps/libfribidi.a .task-build/deps/fri/*.o
  c++ -std=c++11 -O2 -Ivendor/harfbuzz/src -c vendor/harfbuzz/src/harfbuzz.cc -o .task-build/deps/harfbuzz.o
  ar rcs .task-build/deps/libharfbuzz.a .task-build/deps/harfbuzz.o
  touch .task-build/deps/COMPLETE
fi
task_app_dir=$(mktemp -d .task-build/app.XXXXXX)
cp task_support/libass-config.h "$task_app_dir/config.h"
task_cflags=(-std=gnu99 -O2 -D_GNU_SOURCE -D_XPLATFORM_SOURCE -I. -Ilibass -I"$task_app_dir" -Ivendor/freetype/include -I.task-build/deps/ft/include -Ivendor/fribidi/lib -I.task-build/deps/fri -Ivendor/harfbuzz/src)
task_sources=(libass/ass_utils.c libass/ass_string.c libass/ass_strtod.c libass/ass_filesystem.c libass/ass.c libass/ass_library.c libass/ass_cache.c libass/ass_font.c libass/ass_fontselect.c libass/ass_parse.c libass/ass_shaper.c libass/ass_outline.c libass/ass_drawing.c libass/ass_bitmap.c libass/ass_blur.c libass/ass_rasterizer.c libass/ass_render.c libass/ass_render_api.c libass/ass_context_wrap.c libass/ass_bitmap_engine.c libass/ass_arabic_charmap.c libass/c/c_rasterizer.c libass/c/c_blend_bitmaps.c libass/c/c_be_blur.c libass/c/c_blur.c)
task_public_cflags=("${task_cflags[@]}")
if [[ "$1" == target ]]; then
  test -s libass/ass_context_wrap.c
  test -s libass/ass_context_wrap.h
  task_sources+=(libass/ass_context_wrap.c)
  task_cflags+=(-include libass/ass_context_wrap.h)
fi
for src in "${task_sources[@]}"; do
  cc "${task_cflags[@]}" -c "$src" -o "$task_app_dir/$(basename "$src" .c).o"
done
ar rcs "$task_app_dir/libass.a" "$task_app_dir"/*.o
task_libs=("$task_app_dir/libass.a" .task-build/deps/ft/libfreetype.a .task-build/deps/libfribidi.a .task-build/deps/libharfbuzz.a -lm -lc++)
cc "${task_cflags[@]}" task_support/baseline.c "${task_libs[@]}" -o .task-build/baseline

if [[ "$1" == target ]]; then
  task_libs=("$task_app_dir/ass_context_wrap.o" "${task_libs[@]}")
fi
