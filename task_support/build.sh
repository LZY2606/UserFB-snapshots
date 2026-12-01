#!/bin/bash
set -euo pipefail
mkdir -p .task-build build
if [[ $1 == target ]]; then
    test -s dec/push_decoder.c
    test -s dec/push_decoder.h
    test -s examples/push_decode.c
fi
make -B -o enc/enc_kernels_gen.c -o common/common_kernels_gen.c -j2 ARCH=portable CFLAGS='-std=c99 -O2 -Icommon' > .task-build/build.log 2>&1 || { tail -30 .task-build/build.log; exit 20; }
