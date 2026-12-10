#!/usr/bin/env bash
# Count window-b RNG advances and print RNG state at each epoch rollover.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
patch(){
python3 - "$1" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
# count b advances
s=s.replace("""    next_random = next_random * (unsigned long long)25214903917 + 11;
    b = next_random % window;""",
"""    next_random = next_random * (unsigned long long)25214903917 + 11;
    b = next_random % window; g_badv++;""")
# print at rollover. Original:
s=s.replace("""      fseek(fi, file_size / (long long)num_threads * (long long)id, SEEK_SET);
      continue;""",
"""      fseek(fi, file_size / (long long)num_threads * (long long)id, SEEK_SET);
      fprintf(stderr,"ROLLOVER iter_left=%lld rng=%llu badv=%lld wc=%lld\\n",(long long)local_iter,next_random,g_badv,(long long)word_count);
      continue;""")
# New:
s=s.replace("""      stream_pos = stream_start;
      continue;""",
"""      stream_pos = stream_start;
      fprintf(stderr,"ROLLOVER iter_left=%lld rng=%llu badv=%lld wc=%lld\\n",(long long)local_iter,next_random,g_badv,(long long)word_count);
      continue;""")
s=s.replace("void *TrainModelThread(void *id) {",
"long long g_badv=0;\nvoid *TrainModelThread(void *id) {")
open(p,"w").write(s)
PY
}
cp "$W/word2vec.orig.c" "$W/r_orig.c"
cp src/word2vec.c "$W/r_new.c"
patch "$W/r_orig.c"; patch "$W/r_new.c"
cc -O2 -march=native -o "$W/ro" "$W/r_orig.c" -lm -pthread 2>/dev/null
cc -O2 -march=native -o "$W/rn" "$W/r_new.c"  -lm -pthread 2>/dev/null
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 3 -min-count 5 -threads 1 -debug 0)
echo "== orig =="; "$W/ro" -train "$W/corpus.txt" -output "$W/ro.txt" "${ARGS[@]}" 2>&1 >/dev/null | grep ROLLOVER
echo "== new  =="; "$W/rn" -train "$W/corpus.txt" -output "$W/rn.txt" "${ARGS[@]}" 2>&1 >/dev/null | grep ROLLOVER
