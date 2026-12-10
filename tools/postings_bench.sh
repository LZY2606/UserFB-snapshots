#!/bin/sh
# Build the library sources and the posting-list decode benchmark, then run it.
# Usage: sh tools/postings_bench.sh [codec] [seed]
set -e
cd "$(dirname "$0")/.."
OUT=${BUILD_DIR:-build-bench}
mkdir -p "$OUT"
CXX=${CXX:-c++}
CC=${CC:-cc}
FLAGS="-O3 -DNDEBUG -Iheaders"
objs=""
for f in bitpacking bitpackingaligned bitpackingunaligned horizontalbitpacking \
         simdunalignedbitpacking simdbitpacking codecfactory; do
  $CXX -std=c++17 $FLAGS -c src/$f.cpp -o "$OUT/$f.o" &
  objs="$objs $OUT/$f.o"
done
for f in varintdecode streamvbyte; do
  $CC $FLAGS -c src/$f.c -o "$OUT/$f.o" &
  objs="$objs $OUT/$f.o"
done
wait
$CXX -std=c++17 $FLAGS tools/postings_bench.cpp $objs -o "$OUT/postings_bench"
"$OUT/postings_bench" "$@"
