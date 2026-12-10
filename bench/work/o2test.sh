#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
cc -O2 -o "$W/o2_orig" "$W/word2vec.orig.c" -lm -pthread 2>/dev/null
cc -O2 -o "$W/o2_new"  src/word2vec.c        -lm -pthread 2>/dev/null
ARGS=(-size 50 -window 5 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
for mode in "sg_hs:-cbow 0 -negative 0 -hs 1" "sg_neg:-cbow 0 -negative 5 -hs 0"; do
  tag=${mode%%:*}; opts=${mode#*:}
  "$W/o2_orig" -train "$W/corpus.txt" -output "$W/a_$tag.txt" $opts "${ARGS[@]}" >/dev/null 2>&1
  "$W/o2_new"  -train "$W/corpus.txt" -output "$W/b_$tag.txt" $opts "${ARGS[@]}" >/dev/null 2>&1
  if cmp -s "$W/a_$tag.txt" "$W/b_$tag.txt"; then echo "O2 MATCH  $tag"; else echo "O2 DIFFER $tag"; fi
done
