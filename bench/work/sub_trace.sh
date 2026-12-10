#!/usr/bin/env bash
# Trace subsampling decisions (evaluated token, rng, keep/drop) for the first tokens.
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
          { static long long _k=0; if(_k<4000){ fprintf(stderr,"S w=%lld rnd=%llu drop=%d\\n",(long long)word,next_random,(ran < (next_random & 0xFFFF)/(real)65536)); _k++; } }
          if (ran < (next_random & 0xFFFF) / (real)65536) continue;"""
assert anchor in s
s=s.replace(anchor,repl)
open(p,"w").write(s)
PY
}
cp "$W/word2vec.orig.c" "$W/s_orig.c"
cp src/word2vec.c "$W/s_new.c"
patch_sub "$W/s_orig.c"
patch_sub "$W/s_new.c"
cc -O2 -march=native -o "$W/so" "$W/s_orig.c" -lm -pthread 2>/dev/null
cc -O2 -march=native -o "$W/sn" "$W/s_new.c"  -lm -pthread 2>/dev/null
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
"$W/so" -train "$W/corpus.txt" -output "$W/so.txt" "${ARGS[@]}" 2>"$W/sub_o.txt" >/dev/null
"$W/sn" -train "$W/corpus.txt" -output "$W/sn.txt" "${ARGS[@]}" 2>"$W/sub_n.txt" >/dev/null
wc -l "$W/sub_o.txt" "$W/sub_n.txt"
cmp "$W/sub_o.txt" "$W/sub_n.txt" && echo "SUBTRACE IDENTICAL" || { echo "SUBTRACE DIFFERS"; diff "$W/sub_o.txt" "$W/sub_n.txt" | head -8; }
