#!/usr/bin/env bash
# Byte-identical equivalence regression: rebuilt baseline vs current binary.
# Run from the repository root. All paths are relative because this sandbox
# denies absolute-path file access (SIGTRAP); production is unaffected.
set -u
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
cd "$ROOT"
BASE="bench/out/prof/w2v_base"
NEW="bin/word2vec"
CORPORA=(bench/out/corpus.txt bench/out/dirty.txt bench/out/tiny_nonl.txt bench/out/tiny_nl.txt bench/out/empty.txt)
WORK="bench/out/prof/eq"; mkdir -p "$WORK"
PASS=0; FAIL=0
run_case() {
  local corpus="$1"; local tag="$2"; shift 2
  local args=("$@")
  local d="$WORK/case"; mkdir -p "$d"
  "$BASE" -train "$corpus" -output "$d/b.txt" -save-vocab "$d/b.voc" "${args[@]}" >"$d/b.log" 2>&1
  local rb=$?
  "$NEW"  -train "$corpus" -output "$d/n.txt" -save-vocab "$d/n.voc" "${args[@]}" >"$d/n.log" 2>&1
  local rn=$?
  if [ $rb -ne $rn ]; then echo "FAIL[$tag/$(basename $corpus)] exit $rb vs $rn"; FAIL=$((FAIL+1)); return; fi
  if ! cmp -s "$d/b.txt" "$d/n.txt"; then echo "FAIL[$tag/$(basename $corpus)] vectors differ"; FAIL=$((FAIL+1)); return; fi
  if ! cmp -s "$d/b.voc" "$d/n.voc"; then echo "FAIL[$tag/$(basename $corpus)] vocab differ"; FAIL=$((FAIL+1)); return; fi
  PASS=$((PASS+1))
}
SG=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
CB=(-cbow 1 -size 40 -window 3 -negative 0 -hs 1 -sample 1e-4 -iter 7 -min-count 2 -threads 1 -debug 0)
BOTH=(-cbow 0 -size 30 -window 4 -negative 3 -hs 1 -sample 1e-3 -iter 4 -min-count 1 -threads 1 -debug 0)
BIN=(-cbow 0 -size 25 -window 5 -negative 5 -hs 0 -sample 0 -iter 6 -min-count 1 -threads 1 -debug 0 -binary 1)
W1=(-cbow 0 -size 20 -window 1 -negative 3 -hs 1 -sample 0 -iter 3 -min-count 1 -threads 1 -debug 0 -binary 1)
for c in "${CORPORA[@]}"; do
  run_case "$c" sg-text "${SG[@]}"
  run_case "$c" cbow-hs  "${CB[@]}"
  run_case "$c" both     "${BOTH[@]}"
  run_case "$c" sg-binary "${BIN[@]}"
  run_case "$c" window1  "${W1[@]}"
done
d="$WORK/rv"; mkdir -p "$d"
COMMON=(-size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 5 -min-count 5 -threads 1 -debug 0)
"$BASE" -train bench/out/corpus.txt -output "$d/seed.txt" -save-vocab "$d/seed.voc" -cbow 0 "${COMMON[@]}" >/dev/null
"$BASE" -train bench/out/corpus.txt -output "$d/b.txt" -read-vocab "$d/seed.voc" -cbow 0 "${COMMON[@]}" >/dev/null
"$NEW"  -train bench/out/corpus.txt -output "$d/n.txt" -read-vocab "$d/seed.voc" -cbow 0 "${COMMON[@]}" >/dev/null
if cmp -s "$d/b.txt" "$d/n.txt"; then PASS=$((PASS+1)); else echo "FAIL[read-vocab]"; FAIL=$((FAIL+1)); fi
"$BASE" -train bench/out/corpus.txt -output "$d/b.cl" -classes 17 -cbow 0 "${COMMON[@]}" >/dev/null
"$NEW"  -train bench/out/corpus.txt -output "$d/n.cl" -classes 17 -cbow 0 "${COMMON[@]}" >/dev/null
if cmp -s "$d/b.cl" "$d/n.cl"; then PASS=$((PASS+1)); else echo "FAIL[classes]"; FAIL=$((FAIL+1)); fi
for t in 2 4 8; do
  m="$WORK/mt$t"; mkdir -p "$m"
  "$BASE" -train bench/out/corpus.txt -output "$m/b.txt" -cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 3 -min-count 5 -threads $t -debug 0 >/dev/null 2>&1
  "$NEW"  -train bench/out/corpus.txt -output "$m/n.txt" -cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 3 -min-count 5 -threads $t -debug 0 >/dev/null 2>&1
  if head -1 "$m/b.txt" | cmp -s - <(head -1 "$m/n.txt") && [ "$(wc -l < "$m/b.txt")" = "$(wc -l < "$m/n.txt")" ]; then
    PASS=$((PASS+1))
  else echo "FAIL[mt$t shape]"; FAIL=$((FAIL+1)); fi
done
echo "PASS=$PASS FAIL=$FAIL"
[ $FAIL -eq 0 ]
