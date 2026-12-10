#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
W2V_TRACE=1 "$W/t_orig" -train "$W/corpus.txt" -output "$W/to.txt" "${ARGS[@]}" 2>"$W/tr_orig.txt" >/dev/null
W2V_TRACE=1 "$W/t_new"  -train "$W/corpus.txt" -output "$W/tn.txt" "${ARGS[@]}" 2>"$W/tr_new.txt" >/dev/null
wc -l "$W/tr_orig.txt" "$W/tr_new.txt"
cmp "$W/tr_orig.txt" "$W/tr_new.txt" && echo "TRACE IDENTICAL" || echo "TRACE DIFFERS"
