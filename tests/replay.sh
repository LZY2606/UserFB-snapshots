#!/bin/sh
# Build the ingest probe and replay the upload samples that hurt the service.
# Usage: sh tests/replay.sh [basename ...]
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-$ROOT/build-replay}
mkdir -p "$OUT"
CC=${CC:-cc}
$CC -O2 -c "$ROOT/tests/heap_count.c" -o "$OUT/heap_count.o" || exit 1
$CC -O2 -w -include "$ROOT/tests/heap_count.h" -I"$ROOT" \
    "$ROOT/shpopen.c" "$ROOT/dbfopen.c" "$ROOT/safileio.c" \
    "$ROOT/tests/ingest_probe.c" "$OUT/heap_count.o" -o "$OUT/ingest_probe" || exit 1

if [ $# -eq 0 ]; then
    set -- "$ROOT/tests/shape_eg_data/mexico/roads" "$ROOT/tests/shape_eg_data/polygon" \
           "$ROOT"/tests/upload_samples/*.shp
fi
for f in "$@"; do
    b=${f%.shp}
    size=$(cat "$b.shp" "$b.shx" "$b.dbf" 2>/dev/null | wc -c | tr -d ' ')
    printf '%-28s input=%-8s ' "$(basename "$b")" "$size"
    if command -v timeout >/dev/null 2>&1; then T="timeout 20"; else T=""; fi
    start=$(date +%s)
    $T "$OUT/ingest_probe" "$b" >/dev/null 2>"$OUT/last.err"
    rc=$?
    summary=$(tail -1 "$OUT/last.err")
    end=$(date +%s)
    if [ $rc -eq 124 ]; then summary="TIMEOUT after 20 s"; fi
    echo "$summary  wall=$((end - start))s"
done
