#!/usr/bin/env bash
# Ring-buffer the last 8 target positions (b-advances) and dump them at rollover.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
patch(){
python3 - "$1" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
s=s.replace("void *TrainModelThread(void *id) {",
"""void *TrainModelThread(void *id) {
  long long ring_sp[8],ring_sl[8],ring_w[8]; int ring_n=0; long long g_idx=0;
  #define RING_PUSH() do{ ring_sp[ring_n&7]=sentence_position; ring_sl[ring_n&7]=sentence_length; ring_w[ring_n&7]=word; ring_n++; g_idx++; }while(0)""")
s=s.replace("""    next_random = next_random * (unsigned long long)25214903917 + 11;
    b = next_random % window;""",
"""    next_random = next_random * (unsigned long long)25214903917 + 11;
    b = next_random % window; RING_PUSH();""")
dump='''      fprintf(stderr,"ROLLOVER total_targets=%lld last8(sp,sl,w):",g_idx);
      for(int _q=0;_q<8 && _q<ring_n;_q++){int _k=(ring_n-8+_q<0)?_q:(ring_n-8+_q); fprintf(stderr," (%lld,%lld,%lld)",ring_sp[_k&7],ring_sl[_k&7],ring_w[_k&7]);}
      fprintf(stderr,"\\n");'''
s=s.replace("""      fseek(fi, file_size / (long long)num_threads * (long long)id, SEEK_SET);
      continue;""",
"""      fseek(fi, file_size / (long long)num_threads * (long long)id, SEEK_SET);
"""+dump+"""
      continue;""")
s=s.replace("""      stream_pos = stream_start;
      continue;""",
"""      stream_pos = stream_start;
"""+dump+"""
      continue;""")
open(p,"w").write(s)
PY
}
cp "$W/word2vec.orig.c" "$W/k_orig.c"
cp src/word2vec.c "$W/k_new.c"
patch "$W/k_orig.c"; patch "$W/k_new.c"
cc -O2 -march=native -o "$W/ko" "$W/k_orig.c" -lm -pthread 2>/dev/null
cc -O2 -march=native -o "$W/kn" "$W/k_new.c"  -lm -pthread 2>/dev/null
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 2 -min-count 5 -threads 1 -debug 0)
echo "== orig =="; "$W/ko" -train "$W/corpus.txt" -output "$W/ko.txt" "${ARGS[@]}" 2>&1 >/dev/null | grep ROLLOVER
echo "== new  =="; "$W/kn" -train "$W/corpus.txt" -output "$W/kn.txt" "${ARGS[@]}" 2>&1 >/dev/null | grep ROLLOVER
