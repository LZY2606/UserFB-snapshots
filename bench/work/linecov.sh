#!/usr/bin/env bash
# Per-line execution counts for the training function, both versions.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
cc -O3 -march=native -funroll-loops -fprofile-instr-generate -g -Wno-unused-result \
   -o "$W/c_orig" "$W/word2vec.orig.c" -lm -pthread 2>/dev/null
cc -O3 -march=native -funroll-loops -fprofile-instr-generate -g -Wno-unused-result \
   -o "$W/c_new" src/word2vec.c -lm -pthread 2>/dev/null
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
LLVM_PROFILE_FILE="$W/lc_o.profraw" "$W/c_orig" -train "$W/corpus.txt" -output "$W/lco.txt" "${ARGS[@]}" >/dev/null 2>&1
LLVM_PROFILE_FILE="$W/lc_n.profraw" "$W/c_new"  -train "$W/corpus.txt" -output "$W/lcn.txt" "${ARGS[@]}" >/dev/null 2>&1
xcrun llvm-profdata merge "$W/lc_o.profraw" -o "$W/lc_o.profdata" 2>/dev/null
xcrun llvm-profdata merge "$W/lc_n.profraw" -o "$W/lc_n.profdata" 2>/dev/null
xcrun llvm-cov export "$W/c_orig" -instr-profile="$W/lc_o.profdata" "$W/word2vec.orig.c" 2>/dev/null > "$W/cov_orig.json"
xcrun llvm-cov export "$W/c_new"  -instr-profile="$W/lc_n.profdata" src/word2vec.c 2>/dev/null > "$W/cov_new.json"
wc -c "$W/cov_orig.json" "$W/cov_new.json"
