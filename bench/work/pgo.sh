#!/usr/bin/env bash
# Source-based PGO to obtain exact basic-block/region execution counts for both versions.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
build_prof(){ # src, outbin, profraw
  cc -O3 -march=native -funroll-loops -fprofile-instr-generate -Wno-unused-result \
     -o "$2" "$1" -lm -pthread 2>/dev/null
}
export LLVM_PROFILE_FILE="$W/prof_orig.profraw"
build_prof "$W/word2vec.orig.c" "$W/p_orig" dummy
"$W/p_orig" -train "$W/corpus.txt" -output "$W/po.txt" "${ARGS[@]}" >/dev/null 2>&1
export LLVM_PROFILE_FILE="$W/prof_new.profraw"
build_prof src/word2vec.c "$W/p_new" dummy
"$W/p_new" -train "$W/corpus.txt" -output "$W/pn.txt" "${ARGS[@]}" >/dev/null 2>&1
xcrun llvm-profdata merge "$W/prof_orig.profraw" -o "$W/prof_orig.profdata" 2>/dev/null
xcrun llvm-profdata merge "$W/prof_new.profraw"  -o "$W/prof_new.profdata"  2>/dev/null
echo "merged"; ls -la "$W"/*.profdata
