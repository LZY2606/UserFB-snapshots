#!/bin/sh
# Replays the uploaded samples against a sanitizer build of the library and
# times RICE_1 decoding of three generated frames with an optimized build.
# usage: sh tests/tile-replay/run.sh   (from the source root)
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
HERE="$ROOT/tests/tile-replay"
W=$(mktemp -d "${TMPDIR:-/tmp}/tile-replay.XXXXXX")
trap 'rm -rf "$W"' EXIT
echo "== building (asan+ubsan, -O2)"
sh "$HERE/build.sh" "$ROOT" "$W/asan" asan >"$W/build.log" 2>&1 || { cat "$W/build.log"; exit 1; }
sh "$HERE/build.sh" "$ROOT" "$W/opt" opt >>"$W/build.log" 2>&1 || { cat "$W/build.log"; exit 1; }
cc $(cat "$W/asan/cflags") -I"$ROOT" -o "$W/replay" "$HERE/replay.c" "$W/asan/libcfitsio.a" -lz -lm 2>/dev/null
cc -O2 -I"$ROOT" -o "$W/bench" "$HERE/bench.c" "$W/opt/libcfitsio.a" -lz -lm 2>/dev/null
cc -O2 -I"$ROOT" -o "$W/mkimg" "$HERE/mkimg.c" "$W/opt/libcfitsio.a" -lz -lm 2>/dev/null
echo "== replay"
for f in "$HERE"/samples/*.fits; do
  ASAN_OPTIONS=detect_leaks=0 "$W/replay" "$f" >"$W/out.txt" 2>&1
  rc=$?
  sed "s#$HERE/samples/##" "$W/out.txt" | grep -E "ok |error|ERROR: AddressSanitizer|runtime error" | head -3
  [ $rc -ne 0 ] && echo "$(basename "$f") CRASHED rc=$rc"
done
echo "== decode benchmark (user CPU seconds, 4 passes over 3 frames)"
"$W/mkimg" "$W/f16.fits" 16 2048 1024 30 && "$W/mkimg" "$W/f32.fits" 32 1024 1024 3000 && "$W/mkimg" "$W/f8.fits" 8 2048 512 5
"$W/bench" 4 "$W/f16.fits" "$W/f32.fits" "$W/f8.fits"
