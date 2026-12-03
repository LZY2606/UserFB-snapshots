#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build/base
.task-build/fixture generate .task-build/base/input.yuv
.task-build/Thorenc -if .task-build/base/input.yuv -of .task-build/base/stream.bit -rf .task-build/base/encoder.yuv -width 96 -height 64 -n 6 -qp 32 -cdef 0 -clpf 0 -deblocking 1 -encoder_speed 2 -enable_cfl_intra 0 -num_reorder_pics 0 -interp_ref 0 > .task-build/base/encode.log 2>&1
.task-build/Thordec .task-build/base/stream.bit .task-build/base/decoded.yuv > .task-build/base/decode.log 2>&1
.task-build/fixture compare .task-build/base/input.yuv .task-build/base/encoder.yuv .task-build/base/decoded.yuv .task-build/base/stream.bit
