#!/usr/bin/env bash
# Generate reference outputs with the unmodified binary for byte-level comparison.
# NOTE: invoke with relative paths; this sandbox kills absolute-path subprocesses (SIGTRAP).
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
BIN=bin/word2vec
COMMON=(-size 50 -window 5 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
"$BIN" -train "$W/corpus.txt" -output "$W/ref_sg.txt"        -cbow 0 -negative 5 -hs 0 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/ref_sg.bin" -binary 1 -cbow 0 -negative 5 -hs 0 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/ref_cbow_hs.txt"   -cbow 1 -negative 0 -hs 1 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/ref_cbow_hs.bin" -binary 1 -cbow 1 -negative 0 -hs 1 "${COMMON[@]}"
"$BIN" -train "$W/corpus.txt" -output "$W/ref.vec" -save-vocab "$W/ref.vocab" -cbow 0 -negative 5 -hs 0 "${COMMON[@]}"
shasum -a 256 "$W"/ref_sg.txt "$W"/ref_sg.bin "$W"/ref_cbow_hs.txt "$W"/ref_cbow_hs.bin "$W"/ref.vec "$W"/ref.vocab
wc -l "$W/ref.vocab"
