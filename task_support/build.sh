#!/bin/bash
set -euo pipefail
mkdir -p .task-build
src='mdct smallft block envelope window lsp lpc analysis synthesis strict_synthesis psy info floor1 floor0 res0 mapping0 registry codebook sharedbook lookup bitrate vorbisenc'
objects=()
for name in $src; do
 cc -std=c99 -O1 -Iinclude -Ilib -Ivendor/ogg/include -c lib/$name.c -o .task-build/$name.o
 objects+=(.task-build/$name.o)
done
for name in bitwise framing; do
 cc -std=c99 -O1 -Ivendor/ogg/include -c vendor/ogg/src/$name.c -o .task-build/ogg-$name.o
 objects+=(.task-build/ogg-$name.o)
done
ar rcs .task-build/libcodec.a "${objects[@]}"
cc -std=c99 -O1 -Iinclude -Ivendor/ogg/include task_support/baseline.c .task-build/libcodec.a -lm -o .task-build/baseline
