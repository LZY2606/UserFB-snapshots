#!/bin/bash
# Build work/bench_full.c against a given core source tree.
# usage: build_full.sh <out_bin> <core_dir> [extra cc args...]
set -euo pipefail
W="/Users/lzy/pro/UserFB/workspace/C01145/attempts/20261210T044738527831Z/repo/work"
OUT="$1"; CORE="$2"; shift 2 || true
cc -O2 -Wno-unknown-pragmas -w \
   -I"$CORE/include" -I"$CORE/src" -I"$W" \
   "$CORE"/src/*.c "$W/bench_full.c" "$W/instr_hook.c" \
   -o "$OUT" -lm "$@"
echo "built $OUT"
