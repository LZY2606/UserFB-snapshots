#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/palette_checks.c; fi
mkdir -p .task-build build
make -j2 ARCH=generic CFLAGS='-std=c99 -O2 -I common -U__ARM_NEON -U__ARM_NEON__ -U__SSE2__ -include task_support/portability.h'
cc -std=c99 -O2 task_support/baseline.c -o .task-build/baseline
flags=(-std=c99 -O2 -Icommon -U__ARM_NEON -U__ARM_NEON__ -U__SSE2__ -include task_support/portability.h)
cc "${flags[@]}" -Dmain=thor_encoder_entry -c enc/mainenc.c -o .task-build/encoder_entry.o
cc "${flags[@]}" -Dmain=thor_decoder_entry -c dec/maindec.c -o .task-build/decoder_entry.o
objects=(.task-build/encoder_entry.o .task-build/decoder_entry.o)
for object in common/*.o enc/*.o dec/*.o; do
 case "$object" in enc/mainenc.o|dec/maindec.o) continue;; esac
 objects+=("$object")
done
if [[ $mode == target ]]; then
  cc -std=c99 -O2 -I. -Icommon task_support/driver.c tests/palette_checks.c "${objects[@]}" -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in syntax commit rdo stream; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
 .task-build/baseline
build/Thorenc -if .task-build/input444.yuv -of .task-build/stream.bit -rf .task-build/encoder.yuv -width 64 -height 64 -n 5 -subsample 444 -log2_sb_size 6 -qp 24 -intra_period 4 -num_reorder_pics 0 -interp_ref 0 -enable_bipred 0 -encoder_speed 2 -enable_tb_split 1 -enable_pb_split 1 -deblocking 1 -clpf 1 -cdef 0 > .task-build/encoder.log
build/Thordec .task-build/stream.bit .task-build/decoded.yuv > .task-build/decoder.log
cmp .task-build/encoder.yuv .task-build/decoded.yuv
.task-build/baseline check
printf 'THOR_ROUNDTRIP_OK frames=5 filter=deblock+clpf\n' 
cmp .task-build/stream.bit task_support/legacy.bit
cmp .task-build/decoded.yuv task_support/legacy.yuv
