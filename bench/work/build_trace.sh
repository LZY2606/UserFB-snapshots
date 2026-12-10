#!/usr/bin/env bash
# Build traced copies of both implementations and diff their per-target training events.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
trace_patch(){
python3 - "$1" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
# log each training target: sentence position, target word, random window b
s=s.replace(
"""    next_random = next_random * (unsigned long long)25214903917 + 11;
    b = next_random % window;""",
"""    next_random = next_random * (unsigned long long)25214903917 + 11;
    b = next_random % window;
    if(getenv("W2V_TRACE")) fprintf(stderr,"T %lld %lld %lld %lld\\n",(long long)sentence_position,(long long)word,(long long)b,(long long)sentence_length);""")
# log each negative sample target
s=s.replace(
"""            next_random = next_random * (unsigned long long)25214903917 + 11;
            target = table[(next_random >> 16) % table_size];""",
"""            next_random = next_random * (unsigned long long)25214903917 + 11;
            target = table[(next_random >> 16) % table_size];
            if(getenv("W2V_TRACE")) fprintf(stderr,"N %llu\\n",(unsigned long long)target);""")
s=s.replace(
"""            next_random = next_random * (unsigned long long)25214903917 + 11;
            target = UnigramLookup(next_random >> 16);""",
"""            next_random = next_random * (unsigned long long)25214903917 + 11;
            target = UnigramLookup(next_random >> 16);
            if(getenv("W2V_TRACE")) fprintf(stderr,"N %lld\\n",(long long)target);""")
open(p,"w").write(s)
PY
}
cp "$W/word2vec.orig.c" "$W/trace_orig.c"
cp src/word2vec.c "$W/trace_new.c"
trace_patch "$W/trace_orig.c"
trace_patch "$W/trace_new.c"
cc -O2 -march=native -o "$W/t_orig" "$W/trace_orig.c" -lm -pthread 2>/dev/null
cc -O2 -march=native -o "$W/t_new"  "$W/trace_new.c"  -lm -pthread 2>/dev/null
echo built
