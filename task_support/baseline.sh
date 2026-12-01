#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
bash task_support/build.sh
c++ -std=c++11 task_support/make_clip.cc -o .task-build/make_clip
.task-build/make_clip .task-build/input.yuv
.task-build/cmake/app/xvcenc -input-file .task-build/input.yuv -output-file .task-build/clip.xvc -rec-file .task-build/rec.yuv -input-width 64 -input-height 48 -input-bitdepth 8 -internal-bitdepth 8 -sub-gop-length 4 -max-keypic-distance 8 -closed-gop 0 -speed-mode 2 -threads 0 -qp 32
.task-build/cmake/app/xvcdec -bitstream-file .task-build/clip.xvc -output-file .task-build/decoded.yuv -output-bitdepth 8 -threads 0
cmp .task-build/rec.yuv .task-build/decoded.yuv
test "$(wc -c < .task-build/decoded.yuv)" -eq 115200
test -s .task-build/clip.xvc
echo 'XVC_BASELINE frames=25 reconstructed_bytes=115200 exact_reconstruction=1 PASS'
