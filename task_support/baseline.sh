#!/bin/bash
set -euo pipefail
cc -std=c99 task_support/make_input.c -o .task-build/make_input
.task-build/make_input .task-build/fixed.yuv
build/Thorenc -if .task-build/fixed.yuv -of .task-build/fixed.bit -rf .task-build/fixed.rec.yuv -width 64 -height 64 -n 41 -qp 32 -num_reorder_pics 3 -max_num_ref 4 -interp_ref 1 -dyadic_coding 1 -encoder_speed 2 -cdef 0 > .task-build/encode.log 2>&1
build/Thordec .task-build/fixed.bit .task-build/fixed.dec.yuv > .task-build/decode.log 2>&1
cmp .task-build/fixed.rec.yuv .task-build/fixed.dec.yuv
test "$(wc -c < .task-build/fixed.dec.yuv | tr -d ' ')" = 251904
echo 'THOR_BASELINE frames=41 bytes=251904 reorder=3 interp=1 pixels_equal'
