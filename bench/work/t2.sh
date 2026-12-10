#!/usr/bin/env bash
# Same invocation style as direct tool call: relative paths, no vars
set -euo pipefail
cd "$(dirname "$0")/../.."
bin/word2vec -train bench/work/corpus.txt -output bench/work/ref_cbow_hs.txt -cbow 1 -size 50 -window 5 -negative 0 -hs 1 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0
echo OK
