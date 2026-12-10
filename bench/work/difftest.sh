#!/usr/bin/env bash
# Differential testing: original binary vs optimized binary across corpora and option combos.
# Self-contained: builds the reference binary from word2vec.orig.c and regenerates
# the synthetic/dirty corpora if they are absent.
set -uo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
ORIG="$W/w2v_orig"
NEW=bin/word2vec
fail=0; total=0

if [ ! -x "$ORIG" ]; then
  cc -O3 -march=native -funroll-loops -Wno-unused-result -o "$ORIG" "$W/word2vec.orig.c" -lm -pthread 2>/dev/null
fi
[ -f "$W/corpus.txt" ]  || python3 bench/gen_corpus.py --out "$W/corpus.txt" --words 400000 --vocab 60000 --seed 5
[ -f "$W/dirty1.txt" ]  || python3 -I "$W/gen_dirty.py"
[ -f "$W/realistic.txt" ] || true

run_pair(){
  local corpus="$1"; shift
  local tag="$1"; shift
  total=$((total+1))
  "$ORIG" -train "$W/$corpus" -output "$W/o_$tag.out" -save-vocab "$W/o_$tag.voc" "$@" >"$W/o_$tag.log" 2>&1
  local ro=$?
  "$NEW"  -train "$W/$corpus" -output "$W/n_$tag.out" -save-vocab "$W/n_$tag.voc" "$@" >"$W/n_$tag.log" 2>&1
  local rn=$?
  if [ "$ro" != "$rn" ]; then echo "FAIL[$tag] exit codes $ro vs $rn"; fail=$((fail+1)); return; fi
  if [ "$ro" != 0 ]; then echo "SKIP[$tag] both exit $ro"; return; fi
  if cmp -s "$W/o_$tag.out" "$W/n_$tag.out" && cmp -s "$W/o_$tag.voc" "$W/n_$tag.voc"; then
    echo "OK   [$tag]"
  else
    echo "FAIL [$tag]"; fail=$((fail+1))
    cmp "$W/o_$tag.out" "$W/n_$tag.out" | head -2
    cmp "$W/o_$tag.voc" "$W/n_$tag.voc" | head -2
  fi
}

# also test binary output separately (save-vocab path stays text)
run_pair_bin(){
  local corpus="$1"; shift
  local tag="$1"; shift
  total=$((total+1))
  "$ORIG" -train "$W/$corpus" -output "$W/o_$tag.bin" "$@" -binary 1 >/dev/null 2>&1
  local ro=$?
  "$NEW"  -train "$W/$corpus" -output "$W/n_$tag.bin" "$@" -binary 1 >/dev/null 2>&1
  local rn=$?
  if [ "$ro" != "$rn" ]; then echo "FAIL[$tag-bin] exit $ro vs $rn"; fail=$((fail+1)); return; fi
  if cmp -s "$W/o_$tag.bin" "$W/n_$tag.bin"; then echo "OK   [$tag-bin]"; else echo "FAIL [$tag-bin]"; fail=$((fail+1)); fi
}

BASE=(-size 50 -window 5 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
for c in corpus dirty1 dirty2 dirty3 dirty4 dirty5 dirty6; do
  run_pair     "$c.txt" "${c}_sg_neg"   -cbow 0 -negative 5 -hs 0 "${BASE[@]}"
  run_pair_bin "$c.txt" "${c}_sg_neg"   -cbow 0 -negative 5 -hs 0 "${BASE[@]}"
  run_pair     "$c.txt" "${c}_cbow_hs"  -cbow 1 -negative 0 -hs 1 "${BASE[@]}"
  run_pair_bin "$c.txt" "${c}_cbow_hs"  -cbow 1 -negative 0 -hs 1 "${BASE[@]}"
  run_pair     "$c.txt" "${c}_sg_hs"    -cbow 0 -negative 0 -hs 1 "${BASE[@]}"
  run_pair     "$c.txt" "${c}_cbow_neg" -cbow 1 -negative 5 -hs 0 "${BASE[@]}"
  # sample=0 disables subsampling; different window / min-count / size
  run_pair     "$c.txt" "${c}_nosample" -cbow 0 -negative 5 -hs 0 -size 30 -window 3 -sample 0 -iter 4 -min-count 2 -threads 1 -debug 0
done
echo "==== $total cases, $fail failures ===="
exit $fail
