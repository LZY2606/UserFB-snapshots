#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
bash bench/work/build_meter.sh src/word2vec.c >/dev/null 2>&1
for mc in 5 1; do
  echo "--- min-count $mc ---"
  "$W/w2v_meter" -train "$W/stress.txt" -output "$W/stress_out.txt" -cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 2 -min-count $mc -threads 1 -debug 0 2>&1 | grep -E 'Vocab|Words|meter'
done
