#!/usr/bin/env bash
# Bounded trace: only the first 1500 training events, so it runs fast even on the real corpus.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
patch_bounded(){
python3 - "$1" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
s=s.replace(
"""    next_random = next_random * (unsigned long long)25214903917 + 11;
    b = next_random % window;""",
"""    next_random = next_random * (unsigned long long)25214903917 + 11;
    b = next_random % window;
    { static long long _ev=0; if(_ev<1500){ fprintf(stderr,"T sp=%lld w=%lld b=%lld sl=%lld rnd=%llu\\n",(long long)sentence_position,(long long)word,(long long)b,(long long)sentence_length,next_random); _ev++; } }""")
open(p,"w").write(s)
PY
}
cp "$W/word2vec.orig.c" "$W/b_orig.c"
cp src/word2vec.c "$W/b_new.c"
patch_bounded "$W/b_orig.c"
patch_bounded "$W/b_new.c"
cc -O2 -march=native -o "$W/bo" "$W/b_orig.c" -lm -pthread 2>/dev/null
cc -O2 -march=native -o "$W/bn" "$W/b_new.c"  -lm -pthread 2>/dev/null
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
"$W/bo" -train "$W/corpus.txt" -output "$W/bo.txt" "${ARGS[@]}" 2>"$W/bt_o.txt" >/dev/null
"$W/bn" -train "$W/corpus.txt" -output "$W/bn.txt" "${ARGS[@]}" 2>"$W/bt_n.txt" >/dev/null
echo "== orig first 12 =="; sed -n '1,12p' "$W/bt_o.txt"
echo "== new  first 12 =="; sed -n '1,12p' "$W/bt_n.txt"
cmp "$W/bt_o.txt" "$W/bt_n.txt" && echo "BOUNDED TRACE IDENTICAL" || echo "BOUNDED TRACE DIFFERS"
