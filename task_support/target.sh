#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s common/protect.c
test -s common/protect.h
test -s tests/protect_cases.c
test -s examples/protect_demo.c
rm -rf .task-build/protect-demo
bash task_support/run.sh target
cmp task_support/reference/stream.bit .task-build/base/stream.bit
cmp task_support/reference/encoder.yuv .task-build/base/encoder.yuv
cc -std=c99 -O1 examples/protect_demo.c -o .task-build/protect_demo
mkdir -p .task-build/protect-demo
.task-build/protect_demo .task-build/protect-demo
for file in input.yuv mask.txt stream.bit encoder.yuv decoded.yuv; do
  test -s ".task-build/protect-demo/$file"
done
.task-build/Thordec .task-build/protect-demo/stream.bit .task-build/protect-demo/redecoded.yuv > .task-build/protect-demo/redecode.log 2>&1
cmp .task-build/protect-demo/decoded.yuv .task-build/protect-demo/redecoded.yuv
cc -std=c99 -O1 task_support/demo_check.c -o .task-build/demo_check
.task-build/demo_check .task-build/protect-demo
