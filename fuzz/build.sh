#!/usr/bin/env bash
# Builds two copies of the reader harness from the library sources:
#   build/lasread-san   ASan + UBSan (-O1), for replaying damaged files
#   build/lasread       plain -O2, for checksums and the heap high-water mark
#   build/libheappeak.* allocator preload that reports the heap high-water mark
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-$ROOT/build}"
JOBS="${JOBS:-4}"
CXX="${CXX:-clang++}"
CC="${CC:-clang}"
mkdir -p "$OUT/obj-san" "$OUT/obj-rel"
DEFS="-DUNORDERED -DHAVE_UNORDERED_MAP=1 -DLASZIPDLL_EXPORTS"
INC="-I$ROOT/dll -I$ROOT/include/laszip -I$ROOT/src"
SAN="-fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
compile() { # flavor flags...
  local flavor="$1"; shift
  local f o n=0
  for f in "$ROOT"/src/*.cpp; do
    o="$OUT/obj-$flavor/$(basename "$f" .cpp).o"
    [ "$o" -nt "$f" ] && continue
    "$CXX" -std=c++17 -w "$@" $DEFS $INC -c "$f" -o "$o" &
    n=$((n+1)); if [ "$n" -ge "$JOBS" ]; then wait; n=0; fi
  done
  wait
}
compile san -g -O1 $SAN
compile rel -O2
"$CXX" -std=c++17 -w -g -O1 $SAN $INC "$ROOT/fuzz/lasread.cpp" "$OUT"/obj-san/*.o -o "$OUT/lasread-san"
"$CXX" -std=c++17 -w -O2 $INC "$ROOT/fuzz/lasread.cpp" "$OUT"/obj-rel/*.o -o "$OUT/lasread"
"$CXX" -std=c++17 -w -O2 $INC "$ROOT/fuzz/mklaz.cpp" "$OUT"/obj-rel/*.o -o "$OUT/mklaz"
case "$(uname)" in
  Darwin) "$CC" -O2 -dynamiclib "$ROOT/fuzz/heappeak.c" -o "$OUT/libheappeak.dylib" ;;
  *)      "$CC" -O2 -shared -fPIC "$ROOT/fuzz/heappeak.c" -o "$OUT/libheappeak.so" ;;
esac
