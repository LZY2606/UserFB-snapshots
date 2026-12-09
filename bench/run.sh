#!/usr/bin/env bash
# Builds word2vec and times one small training job the way our nightly jobs run it.
# Usage: bench/run.sh [extra word2vec args...]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${BENCH_DIR:-$ROOT/bench/out}"
mkdir -p "$WORK" "$ROOT/bin"
make -s -C "$ROOT/src" word2vec
[ -f "$WORK/corpus.txt" ] || python3 "$ROOT/bench/gen_corpus.py" --out "$WORK/corpus.txt" --words 400000 --vocab 60000 --seed 5
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
if [ "$(uname)" = Darwin ]; then TIME=(/usr/bin/time -l); else TIME=(/usr/bin/time -v); fi
"${TIME[@]}" "$ROOT/bin/word2vec" -train "$WORK/corpus.txt" -output "$WORK/vectors.txt" "${ARGS[@]}" "$@" 2>&1 \
  | grep -Ei 'real|user|maximum resident|instructions retired|elapsed|Starting'
shasum -a 256 "$WORK/vectors.txt" | cut -c1-16
