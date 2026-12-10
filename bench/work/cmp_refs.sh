#!/usr/bin/env bash
# Byte-identical regression: optimized binary vs reference outputs from the original.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
BIN=bin/word2vec
COMMON=(-size 50 -window 5 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
fail=0
check(){ if cmp -s "$1" "$2"; then echo "OK   $(basename "$1")"; else echo "FAIL $(basename "$1")"; fail=1; fi; }

"$BIN" -train "$W/corpus.txt" -output "$W/new_sg.txt"        -cbow 0 -negative 5 -hs 0 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/new_sg.bin" -binary 1 -cbow 0 -negative 5 -hs 0 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/new_cbow_hs.txt"   -cbow 1 -negative 0 -hs 1 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/new_cbow_hs.bin" -binary 1 -cbow 1 -negative 0 -hs 1 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/new_cbow_neg.txt"  -cbow 1 -negative 5 -hs 0 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/new_sg_hs.txt"     -cbow 0 -negative 0 -hs 1 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/new.vec" -save-vocab "$W/new.vocab" -cbow 0 -negative 5 -hs 0 "${COMMON[@]}"

check "$W/new_sg.txt"       "$W/ref_sg.txt"
check "$W/new_sg.bin"       "$W/ref_sg.bin"
check "$W/new_cbow_hs.txt"  "$W/ref_cbow_hs.txt"
check "$W/new_cbow_hs.bin"  "$W/ref_cbow_hs.bin"
check "$W/new.vec"          "$W/ref.vec"
check "$W/new.vocab"        "$W/ref.vocab"
exit $fail
