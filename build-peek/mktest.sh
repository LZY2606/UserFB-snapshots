#!/bin/bash
# Build one tests/test_*.c against the frame-peek standalone static lib.
# usage: mktest.sh <test_name_without_.c> [san]
set -euo pipefail
REPO=/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo
NAME="$1"
SAN="${2:-}"
if [ "$SAN" = "san" ]; then
  LIB="$REPO/build-peek-san/libblosc2.a"
  OUT="$REPO/build-peek/testrun/san_$NAME"
  FLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined"
else
  LIB="$REPO/build-peek/libblosc2.a"
  OUT="$REPO/build-peek/testrun/$NAME"
  FLAGS="-O1 -g"
fi
/usr/bin/clang $FLAGS -DBLOSC_TESTING \
  -I"$REPO/include" -I"$REPO/blosc" -I"$REPO/internal-complibs/lz4" \
  "$REPO/tests/$NAME.c" "$LIB" -lpthread -lm -o "$OUT" 2> "$OUT.build.log" || {
  echo "BUILD FAILED: $NAME"; tail -20 "$OUT.build.log"; exit 1;
}
echo "$OUT"
