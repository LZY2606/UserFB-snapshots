#!/bin/bash
# Build a static libblosc2 (BloscLZ + bundled LZ4, generic shuffle) without CMake.
# usage: tools/frame-peek/build.sh [outdir] [extra CFLAGS...]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-$ROOT/build-peek}"; shift || true
CFLAGS="-O2 -g ${*:-}"
CC="${CC:-cc}"
mkdir -p "$OUT/obj" "$OUT/cfg"
printf '#ifndef _CONFIGURATION_HEADER_GUARD_H_\n#define _CONFIGURATION_HEADER_GUARD_H_\n#endif\n' > "$OUT/cfg/config.h"
LZ4="$ROOT/internal-complibs/lz4"
srcs=()
for f in "$ROOT"/blosc/*.c; do
  case "$(basename "$f")" in
    *-sse2.c|*-avx2.c|*-avx512.c|*-neon.c|*-altivec.c|*-ssse3.c) continue ;;
  esac
  srcs+=("$f")
done
srcs+=("$LZ4/lz4.c" "$LZ4/lz4hc.c")
pids=()
for f in "${srcs[@]}"; do
  o="$OUT/obj/$(basename "${f%.c}").o"
  "$CC" $CFLAGS -c -I"$OUT/cfg" -I"$ROOT/include" -I"$ROOT/blosc" -I"$LZ4" "$f" -o "$o" &
  pids+=($!)
  if [ "${#pids[@]}" -ge 4 ]; then wait "${pids[0]}"; pids=("${pids[@]:1}"); fi
done
for p in "${pids[@]}"; do wait "$p"; done
rm -f "$OUT/libblosc2.a"
ar rcs "$OUT/libblosc2.a" "$OUT"/obj/*.o
echo "$OUT/libblosc2.a"
