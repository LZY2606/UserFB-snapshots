#!/bin/bash
set -euo pipefail
mkdir -p .task-build
cmake -S deps/opus -B .task-build/opus -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_BUILD_TYPE=Release -DOPUS_BUILD_PROGRAMS=OFF -DOPUS_BUILD_TESTING=OFF -DOPUS_BUILD_SHARED_LIBRARY=OFF -DOPUS_DISABLE_INTRINSICS=ON > .task-build/opus-config.log 2>&1
cmake --build .task-build/opus --clean-first -j 4 > .task-build/opus-build.log 2>&1
for unit in opusenc opus_header ogg_packer picture random resample unicode_support; do
  cc -std=c99 -O2 -DHAVE_CONFIG_H -Itask_support -Iinclude -Isrc -Ideps/opus/include -c "src/$unit.c" -o ".task-build/$unit.o"
done
ar rcs .task-build/libopusenc.a .task-build/opusenc.o .task-build/opus_header.o .task-build/ogg_packer.o .task-build/picture.o .task-build/random.o .task-build/resample.o .task-build/unicode_support.o
cc -std=c99 -O2 -Iinclude -Ideps/opus/include -Itask_support task_support/baseline.c .task-build/libopusenc.a .task-build/opus/libopus.a -lm -o .task-build/baseline
