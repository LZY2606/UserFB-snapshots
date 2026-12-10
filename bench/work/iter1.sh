#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
# iter 1: if identical, epoch-1 logic is correct and only epoch rollover differs
for extra in "-cbow 0 -negative 5 -hs 0" "-cbow 0 -negative 0 -hs 1" "-cbow 1 -negative 5 -hs 0"; do
  "$W/w2v_orig" -train "$W/corpus.txt" -output "$W/i1o.txt" $extra -size 50 -window 5 -sample 1e-5 -iter 1 -min-count 5 -threads 1 -debug 0 >/dev/null 2>&1
  bin/word2vec        -train "$W/corpus.txt" -output "$W/i1n.txt" $extra -size 50 -window 5 -sample 1e-5 -iter 1 -min-count 5 -threads 1 -debug 0 >/dev/null 2>&1
  if cmp -s "$W/i1o.txt" "$W/i1n.txt"; then echo "iter1 MATCH  [$extra]"; else echo "iter1 DIFFER [$extra]"; fi
done
