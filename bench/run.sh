#!/usr/bin/env bash
# Rescoring benchmark: score decoder n-best lists with the quantized trie
# model we ship to the rescoring workers.
set -euo pipefail
cd "$(dirname "$0")/.."
make -j4 -s
W=${WORK:-bench/work}
mkdir -p "$W"
[ -s "$W/lm.arpa" ] || python3 bench/gen_lm.py --arpa "$W/lm.arpa" --text "$W/train.txt"
[ -s "$W/lm.qtrie" ] || bin/build_binary -q 8 -b 8 -a 22 trie "$W/lm.arpa" "$W/lm.qtrie" >/dev/null
[ -s "$W/nbest.txt" ] || python3 bench/gen_nbest.py --text "$W/train.txt" --groups 250 --size 200 --out "$W/nbest.txt"
python3 bench/measure.py bin/query "$W/lm.qtrie" "$W/nbest.txt"
