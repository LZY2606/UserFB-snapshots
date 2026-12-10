#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
cc -g -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/w2v_dbg src/word2vec.c -lm -pthread
for off in 712 736 752 968 984 1036 1168 1184 1196 1344 1392 1492 1504 2172; do
  addr=$(printf "0x%x" $((0x100000000 + off)))
  # find actual __TEXT base
  base=$(otool -l bench/work/w2v_dbg | awk '/segname __TEXT/{getline; print $2; exit}')
  printf 'offset %s -> ' "$off"
  atos -arch arm64 -o bench/work/w2v_dbg -l "$base" "$(printf '0x%x' $((base + off)))" 2>/dev/null || true
done
