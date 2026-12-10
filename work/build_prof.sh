#!/bin/bash
# Build the UNCHANGED bench driver with the MSX core at -O2 plus the local
# instruction-count hook.  Usage: build_prof.sh [output_bin] [extra cc args...]
set -euo pipefail
REPO="/Users/lzy/pro/UserFB/workspace/C01145/attempts/20261210T044738527831Z/repo"
W="$REPO/work"
CORE="$REPO/MSX Core"
OUT="${1:-$W/bench_prof}"
shift || true
cc -O2 -Wno-unknown-pragmas -w \
   -I"$CORE/include" -I"$CORE/src" \
   "$CORE"/src/*.c "$REPO/bench/stagnant_bench.c" "$W/instr_hook.c" \
   -o "$OUT" -lm "$@"
echo "built $OUT"
