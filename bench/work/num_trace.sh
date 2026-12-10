#!/usr/bin/env bash
# Numeric trace of the first hierarchical-softmax updates in skip-gram.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
patch_num(){
python3 - "$1" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
# SG HS dot product: print word, node d, f, g, and syn0[l1] element 0
s=s.replace(
"""        if (hs) for (d = 0; d < vocab[word].codelen; d++) {
          f = 0;
          l2 = vocab[word].point[d] * layer1_size;
          // Propagate hidden -> output
          for (c = 0; c < layer1_size; c++) f += syn0[c + l1] * syn1[c + l2];""",
"""        if (hs) for (d = 0; d < vocab[word].codelen; d++) {
          f = 0;
          l2 = vocab[word].point[d] * layer1_size;
          for (c = 0; c < layer1_size; c++) f += syn0[c + l1] * syn1[c + l2];
          { static long long _h=0; if(_h<25){ fprintf(stderr,"HS word=%lld d=%lld l1=%lld l2=%lld f=%.9g s0=%.9g\\n",(long long)word,(long long)d,(long long)l1,(long long)l2,(double)f,(double)syn0[l1]); _h++; } }""")
open(p,"w").write(s)
PY
}
cp "$W/word2vec.orig.c" "$W/num_orig.c"
cp src/word2vec.c "$W/num_new.c"
patch_num "$W/num_orig.c"
patch_num "$W/num_new.c"
cc -O2 -march=native -o "$W/no" "$W/num_orig.c" -lm -pthread 2>/dev/null
cc -O2 -march=native -o "$W/nn" "$W/num_new.c"  -lm -pthread 2>/dev/null
ARGS=(-cbow 0 -size 50 -window 5 -negative 0 -hs 1 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
"$W/no" -train "$W/corpus.txt" -output "$W/no.txt" "${ARGS[@]}" 2>"$W/num_o.txt" >/dev/null
"$W/nn" -train "$W/corpus.txt" -output "$W/nn.txt" "${ARGS[@]}" 2>"$W/num_n.txt" >/dev/null
echo "== orig =="; sed -n '1,8p' "$W/num_o.txt"
echo "== new  =="; sed -n '1,8p' "$W/num_n.txt"
cmp "$W/num_o.txt" "$W/num_n.txt" && echo "NUMERIC IDENTICAL" || echo "NUMERIC DIFFERS"
