#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s common/protect.c
test -s common/protect.h
test -s tests/protect_cases.c
test -s examples/protect_demo.c
rm -rf .task-build/protect-demo
bash task_support/build.sh
mkdir -p .task-build/protect-demo

# Reference material and a standard protection map for the end-to-end cases.
.task-build/fixture generate .task-build/protect-demo/input.yuv
awk 'BEGIN{printf "THOR_PROTECT_V1 96 64 6\n"; for(f=0;f<6;f++){for(i=0;i<96;i++){cx=i%12; cy=int(i/12); v=((cx+f)%12<3 && (cy+(f%3))<3)?1:0; printf "%d ", v;} printf "\n"}}' \
  > .task-build/protect-demo/stdmask.txt

cc -std=c99 -O1 examples/protect_demo.c -o .task-build/protect_demo
cc -std=c99 -O1 task_support/demo_check.c -o .task-build/demo_check

# Build the unit-test binary against every common object so the protected
# block, filter and reference logic is exercised through the real codec.
cc -std=c99 -O1 -I. -Icommon -I task_support task_support/driver.c tests/protect_cases.c common/*.o -lm -o .task-build/target

mkdir -p .task-build/protect-demo
THOR_ENC_BIN="$PWD/.task-build/Thorenc" \
THOR_DEC_BIN="$PWD/.task-build/Thordec" \
THOR_INPUT_YUV="$PWD/.task-build/protect-demo/input.yuv" \
THOR_TEST_MASK="$PWD/.task-build/protect-demo/stdmask.txt" \
THOR_WORKDIR="$PWD/.task-build/protect-demo" \
  .task-build/target

# End-to-end demonstration program.
rm -rf .task-build/protect-demo/demo
THOR_ENC_BIN="$PWD/.task-build/Thorenc" \
THOR_DEC_BIN="$PWD/.task-build/Thordec" \
  .task-build/protect_demo .task-build/protect-demo/demo

for file in input.yuv mask.txt stream.bit encoder.yuv decoded.yuv; do
  test -s ".task-build/protect-demo/demo/$file"
done
.task-build/Thordec .task-build/protect-demo/demo/stream.bit .task-build/protect-demo/demo/redecoded.yuv
cmp .task-build/protect-demo/demo/decoded.yuv .task-build/protect-demo/demo/redecoded.yuv
.task-build/demo_check .task-build/protect-demo/demo
