#!/usr/bin/env bash
# Extra bit-identity coverage: -read-vocab round trip and -classes clustering.
set -uo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
O="$W/w2v_orig"; N=bin/word2vec
if [ ! -x "$O" ]; then
  cc -O3 -march=native -funroll-loops -Wno-unused-result -o "$O" "$W/word2vec.orig.c" -lm -pthread 2>/dev/null
fi
[ -f "$W/corpus.txt" ] || python3 bench/gen_corpus.py --out "$W/corpus.txt" --words 400000 --vocab 60000 --seed 5
BASE=(-size 50 -window 5 -sample 1e-5 -iter 6 -min-count 5 -threads 1 -debug 0)
fail=0

# produce a vocab file with the ORIGINAL binary, then both read it back
"$O" -train "$W/corpus.txt" -output "$W/rv_ignore.txt" -save-vocab "$W/rv.voc" -cbow 0 -negative 5 -hs 0 "${BASE[@]}" >/dev/null 2>&1
for extra in "-cbow 0 -negative 5 -hs 0" "-cbow 1 -negative 0 -hs 1"; do
  "$O" -train "$W/corpus.txt" -read-vocab "$W/rv.voc" -output "$W/orv.txt" $extra "${BASE[@]}" >/dev/null 2>&1
  "$N" -train "$W/corpus.txt" -read-vocab "$W/rv.voc" -output "$W/nrv.txt" $extra "${BASE[@]}" >/dev/null 2>&1
  if cmp -s "$W/orv.txt" "$W/nrv.txt"; then echo "OK read-vocab [$extra]"; else echo "FAIL read-vocab [$extra]"; fail=1; fi
done

# classes output (k-means)
for k in 5 37; do
  "$O" -train "$W/corpus.txt" -output "$W/oc$k.txt" -classes $k -cbow 0 -negative 5 -hs 0 "${BASE[@]}" >/dev/null 2>&1
  "$N" -train "$W/corpus.txt" -output "$W/nc$k.txt" -classes $k -cbow 0 -negative 5 -hs 0 "${BASE[@]}" >/dev/null 2>&1
  if cmp -s "$W/oc$k.txt" "$W/nc$k.txt"; then echo "OK classes=$k"; else echo "FAIL classes=$k"; fail=1; fi
done

# binary + classes not a valid combo; also test size not multiple of 4 (vectorization tails)
for sz in 1 3 7 17 53 100; do
  "$O" -train "$W/corpus.txt" -output "$W/os.txt" -size $sz -cbow 0 -negative 5 -hs 0 -window 5 -sample 1e-5 -iter 4 -min-count 5 -threads 1 -debug 0 >/dev/null 2>&1
  "$N" -train "$W/corpus.txt" -output "$W/ns.txt" -size $sz -cbow 0 -negative 5 -hs 0 -window 5 -sample 1e-5 -iter 4 -min-count 5 -threads 1 -debug 0 >/dev/null 2>&1
  if cmp -s "$W/os.txt" "$W/ns.txt"; then echo "OK size=$sz"; else echo "FAIL size=$sz"; fail=1; fi
done
echo "EXTRA fail=$fail"; exit $fail
