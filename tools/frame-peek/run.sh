#!/bin/bash
# Build the library and frame_peek, then show what peeking into a big frame costs.
#   tools/frame-peek/run.sh            peek into a 200000-chunk frame
#   SANITIZE=1 tools/frame-peek/run.sh  same with ASan/UBSan, plus a damaged-frame smoke run
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
if [ "${SANITIZE:-0}" = 1 ]; then
  FLAGS="-O1 -fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined"
  OUT="$ROOT/build-peek-san"
else
  FLAGS=""
  OUT="$ROOT/build-peek"
fi
"$HERE/build.sh" "$OUT" $FLAGS >/dev/null
cc -O1 -g $FLAGS -I"$ROOT/include" "$HERE/frame_peek.c" "$OUT/libblosc2.a" -lpthread -o "$OUT/frame_peek"
"$OUT/frame_peek" make "$OUT/big.b2frame" 200000
"$OUT/frame_peek" peek "$OUT/big.b2frame"
if [ "${SANITIZE:-0}" = 1 ]; then
  "$OUT/frame_peek" make "$OUT/small.b2frame" 40 noise
  ASAN_OPTIONS=detect_leaks=0 "$OUT/frame_peek" smoke "$OUT/small.b2frame" 320
fi
