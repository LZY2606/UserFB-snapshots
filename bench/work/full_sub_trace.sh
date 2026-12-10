#!/usr/bin/env bash
# Full indexed subsampling trace; locate the first decision where the two runs diverge.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
patch_sub(){
python3 - "$1" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
anchor="""          next_random = next_random * (unsigned long long)25214903917 + 11;
          if (ran < (next_random & 0xFFFF) / (real)65536) continue;"""
repl="""          next_random = next_random * (unsigned long long)25214903917 + 11;
          { extern long long g_seq; g_seq++; fprintf(stderr,"%lld w=%lld rnd=%llu drop=%d\\n",g_seq,(long long)word,next_random,(ran < (next_random & 0xFFFF)/(real)65536)); }
          if (ran < (next_random & 0xFFFF) / (real)65536) continue;"""
assert anchor in s
s=s.replace(anchor,repl)
s=s.replace("void *TrainModelThread(void *id) {",
"long long g_seq=0;\nvoid *TrainModelThread(void *id) {")
open(p,"w").write(s)
PY
}
cp "$W/word2vec.orig.c" "$W/f_orig.c"
cp src/word2vec.c "$W/f_new.c"
patch_sub "$W/f_orig.c"; patch_sub "$W/f_new.c"
cc -O2 -march=native -o "$W/fo" "$W/f_orig.c" -lm -pthread 2>/dev/null
cc -O2 -march=native -o "$W/fn" "$W/f_new.c"  -lm -pthread 2>/dev/null
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
"$W/fo" -train "$W/corpus.txt" -output "$W/fo.txt" "${ARGS[@]}" 2>"$W/full_o.txt" >/dev/null
"$W/fn" -train "$W/corpus.txt" -output "$W/fn.txt" "${ARGS[@]}" 2>"$W/full_n.txt" >/dev/null
wc -l "$W/full_o.txt" "$W/full_n.txt"
cmp "$W/full_o.txt" "$W/full_n.txt" && echo IDENTICAL || { echo "FIRST DIFF:"; diff "$W/full_o.txt" "$W/full_n.txt" | head -6; }
