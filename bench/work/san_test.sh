#!/usr/bin/env bash
# AddressSanitizer + UBSan run over the dirty corpora to validate the refactor memory-safety.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wno-unused-result \
   -o "$W/w2v_san" src/word2vec.c -lm -pthread 2>/dev/null
BASE=(-size 50 -window 5 -sample 1e-5 -iter 3 -min-count 5 -threads 1 -debug 0)
for c in corpus dirty1 dirty2 dirty3 dirty4 dirty5 dirty6 realistic; do
  echo "--- $c sg-neg ---"
  "$W/w2v_san" -train "$W/$c.txt" -output "$W/san.txt" -cbow 0 -negative 5 -hs 0 "${BASE[@]}" 2>&1 | grep -iE 'ERROR|runtime error|Sanitizer' || echo "clean"
  echo "--- $c cbow-hs ---"
  "$W/w2v_san" -train "$W/$c.txt" -output "$W/san.txt" -cbow 1 -negative 0 -hs 1 "${BASE[@]}" 2>&1 | grep -iE 'ERROR|runtime error|Sanitizer' || echo "clean"
done
echo "SANITIZER DONE"
