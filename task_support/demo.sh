#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s examples/wide_audio_demo.c
mkdir -p .task-build
includes='-I. -Iinclude'
for directory in libs/*/include; do includes="$includes -I$directory"; done
cc -std=c99 -O2 $includes libs/linne_encoder/src/*.c libs/linne_decoder/src/*.c libs/linne_coder/src/*.c libs/linne_internal/src/*.c libs/linne_network/src/*.c libs/lpc/src/*.c libs/static_huffman/src/*.c libs/bit_stream/src/*.c examples/wide_audio_demo.c -lm -o .task-build/demo
rm -f .task-build/wide32.linne .task-build/wide32.pcm
.task-build/demo > .task-build/demo.log
cat .task-build/demo.log
grep -qx 'WIDE_AUDIO_DEMO samples=2048 channels=2 PCM_EXACT' .task-build/demo.log
test -s .task-build/wide32.linne
test "$(wc -c < .task-build/wide32.pcm | tr -d ' ')" = 16384
