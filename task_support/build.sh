#!/bin/bash
set -euo pipefail
mkdir -p .task-build/x264
(
cd .task-build/x264
bash ../../configure --disable-cli --disable-asm --disable-opencl --enable-static --bit-depth=8 --chroma-format=420 --disable-avs --disable-swscale --disable-lavf --disable-ffms --disable-gpac --disable-lsmash
make clean
make -j2 libx264.a
)
cc -std=c99 -O1 -I. -I.task-build/x264 task_support/baseline.c .task-build/x264/libx264.a -lm -lpthread -o .task-build/baseline
