#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build
# Upstream Makefile relies on generated include dependencies from a prior build.
# Generate both includes before the first parallel compile on a restored tree.
for stem in common/common_kernels enc/enc_kernels; do
  if [[ ! -s ${stem}_gen.c || ${stem}.c -nt ${stem}_gen.c || scripts/lbd_to_hbd.sh -nt ${stem}_gen.c ]]; then
    sh scripts/lbd_to_hbd.sh "${stem}.c" "${stem}_gen.c"
  fi
done
make -j4 ARCH=scalar ENCODER_PROGRAM=.task-build/Thorenc DECODER_PROGRAM=.task-build/Thordec CFLAGS='-std=c99 -O1 -I common -U__ARM_NEON -U__SSE2__ -DCONFIG_BIG_ENDIAN=0'
cc -std=c99 -O1 task_support/fixture.c -o .task-build/fixture
