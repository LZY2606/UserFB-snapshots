#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s examples/field_pair_demo.c
command -v ffmpeg >/dev/null
bash task_support/build.sh
cc -std=c99 -O2 -Isrc/y262 examples/field_pair_demo.c .task-build/liby262.a -pthread -lm -o .task-build/field-pair-demo
cc -std=c99 -O2 task_support/field_output_check.c -o .task-build/field-output-check
rm -f .task-build/field-pairs.m2v .task-build/field-pairs-recon.yuv .task-build/field-pairs-decoded.yuv
.task-build/field-pair-demo | tee .task-build/field-pair-demo.log
grep -qx 'FIELD_PAIR_DEMO pairs=8 fields=16' .task-build/field-pair-demo.log
test -s .task-build/field-pairs.m2v
test -s .task-build/field-pairs-recon.yuv
.task-build/field-output-check headers .task-build/field-pairs.m2v
ffmpeg -v error -i .task-build/field-pairs.m2v -fps_mode passthrough -pix_fmt yuv420p -f rawvideo -y .task-build/field-pairs-decoded.yuv
.task-build/field-output-check pixels .task-build/field-pairs-recon.yuv .task-build/field-pairs-decoded.yuv
