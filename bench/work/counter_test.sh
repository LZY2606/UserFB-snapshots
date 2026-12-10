#!/usr/bin/env bash
# Compare aggregate training counters between original and new over a full run.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
add_counters(){
python3 - "$1" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
s=s.replace("  real *neu1 = (real *)calloc(layer1_size, sizeof(real));",
"""  static volatile long long g_read,g_kept,g_sub,g_pos,g_pair,g_neg;
  long long c_read=0,c_kept=0,c_sub=0,c_pos=0,c_pair=0,c_neg=0;
  real *neu1 = (real *)calloc(layer1_size, sizeof(real));""")
s=s.replace("""        word_count++;
        if (word == 0) break;""",
"""        word_count++; c_read++;
        if (word == 0) break;""")
# subsampling drop (both implementations share this line)
s=s.replace("""          if (ran < (next_random & 0xFFFF) / (real)65536) continue;""",
"""          if (ran < (next_random & 0xFFFF) / (real)65536) { c_sub++; continue; }""")
s=s.replace("""        sen[sentence_length] = word;
        sentence_length++;""",
"""        sen[sentence_length] = word;
        sentence_length++; c_kept++;""")
s=s.replace("""    word = sen[sentence_position];
    if (word == -1) continue;""",
"""    word = sen[sentence_position];
    if (word == -1) continue;
    c_pos++;""")
s=s.replace("""        l1 = last_word * layer1_size;
        for (c = 0; c < layer1_size; c++) neu1e[c] = 0;""",
"""        l1 = last_word * layer1_size;
        c_pair++;
        for (c = 0; c < layer1_size; c++) neu1e[c] = 0;""")
s=s.replace("""        if (negative > 0) for (d = 0; d < negative + 1; d++) {""",
"""        if (negative > 0) for (d = 0; d < negative + 1; d++) { c_neg++;""")
s=s.replace("  free(neu1);",
"""  __sync_fetch_and_add(&g_read,c_read);__sync_fetch_and_add(&g_kept,c_kept);
  __sync_fetch_and_add(&g_sub,c_sub);__sync_fetch_and_add(&g_pos,c_pos);
  __sync_fetch_and_add(&g_pair,c_pair);__sync_fetch_and_add(&g_neg,c_neg);
  if((long long)id==0) fprintf(stderr,"CNT read=%lld kept=%lld sub=%lld pos=%lld pair=%lld neg=%lld\\n",
    g_read,g_kept,g_sub,g_pos,g_pair,g_neg);
  free(neu1);""")
open(p,"w").write(s)
PY
}
cp "$W/word2vec.orig.c" "$W/c_orig.c"
cp src/word2vec.c "$W/c_new.c"
add_counters "$W/c_orig.c"
add_counters "$W/c_new.c"
cc -O2 -march=native -o "$W/co" "$W/c_orig.c" -lm -pthread 2>/dev/null
cc -O2 -march=native -o "$W/cn" "$W/c_new.c"  -lm -pthread 2>/dev/null
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
echo "== orig =="; "$W/co" -train "$W/corpus.txt" -output "$W/co.txt" "${ARGS[@]}" 2>&1 >/dev/null | grep CNT
echo "== new  =="; "$W/cn" -train "$W/corpus.txt" -output "$W/cn.txt" "${ARGS[@]}" 2>&1 >/dev/null | grep CNT
