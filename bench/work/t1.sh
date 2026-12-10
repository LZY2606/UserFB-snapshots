#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
W="$ROOT/bench/work"
BIN="$ROOT/bin/word2vec"
"$BIN" -train "$W/corpus.txt" -output "$W/ref_cbow_hs.txt" -cbow 1 -size 50 -window 5 -negative 0 -hs 1 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0
echo OK
