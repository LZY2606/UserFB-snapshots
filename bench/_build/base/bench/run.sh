#!/usr/bin/env bash
# Build the MSX core sources together with stagnant_bench.c and run the
# stagnant-water chloramine benchmark.  Extra arguments are passed to stagnant_bench
# (default: 0.0001 1.0e-8 12 300).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
core="$here/../MSX Core"
out="$here/_build"
mkdir -p "$out"
${CC:-cc} -O2 -Wno-unknown-pragmas -w -I"$core/include" -I"$core/src" \
    "$core"/src/*.c "$here/stagnant_bench.c" -o "$out/stagnant_bench" -lm
args=("$@")
if [ ${#args[@]} -eq 0 ]; then args=(0.0001 1.0e-8 12 300); fi
if [ "$(uname)" = Darwin ]; then
    /usr/bin/time -l "$out/stagnant_bench" "${args[@]}" 2> "$out/time.txt"
    grep -E "real|instructions retired|maximum resident" "$out/time.txt" || true
else
    /usr/bin/time -v "$out/stagnant_bench" "${args[@]}" 2> "$out/time.txt"
    grep -E "Elapsed|Maximum resident" "$out/time.txt" || true
fi
