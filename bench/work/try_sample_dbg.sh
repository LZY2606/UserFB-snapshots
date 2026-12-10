#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
cc -g -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/w2v_dbg src/word2vec.c -lm -pthread
bench/work/w2v_dbg -train bench/work/corpus.txt -output bench/work/dbg_out.txt -cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0 &
P=$!
sleep 0.4
sample $P 2 -mayDie -file bench/work/sample_dbg.txt >/dev/null 2>&1 || echo "sample failed rc=$?"
wait $P || true
echo done
