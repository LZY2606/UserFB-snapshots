#!/usr/bin/env bash
# Build an instrumented profiling copy of word2vec (not the shipped binary).
set -euo pipefail
cd "$(dirname "$0")/../.."
cp src/word2vec.c bench/work/w2v_prof.c
python3 - bench/work/w2v_prof.c <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()

# phase timers
s = s.replace(
"void TrainModel() {",
"""static double prof_now(void){ return clock()/(double)CLOCKS_PER_SEC; }
void TrainModel() {""")

s = s.replace(
"  if (read_vocab_file[0] != 0) ReadVocab(); else LearnVocabFromTrainFile();",
"""  double t0=prof_now();
  if (read_vocab_file[0] != 0) ReadVocab(); else LearnVocabFromTrainFile();
  fprintf(stderr,"[prof] learn vocab: %.3f s\\n", prof_now()-t0); t0=prof_now();""")

s = s.replace(
"  InitNet();\n  if (negative > 0) InitUnigramTable();",
"""  InitNet();
  fprintf(stderr,"[prof] init net: %.3f s\\n", prof_now()-t0); t0=prof_now();
  if (negative > 0) InitUnigramTable();
  fprintf(stderr,"[prof] unigram table: %.3f s\\n", prof_now()-t0); t0=prof_now();""")

s = s.replace(
"""#else
  pthread_t *pt = (pthread_t *)malloc(num_threads * sizeof(pthread_t));
  for (a = 0; a < num_threads; a++) pthread_create(&pt[a], NULL, TrainModelThread, (void *)a);
  for (a = 0; a < num_threads; a++) pthread_join(pt[a], NULL);
  free(pt);
#endif""",
"""#else
  pthread_t *pt = (pthread_t *)malloc(num_threads * sizeof(pthread_t));
  for (a = 0; a < num_threads; a++) pthread_create(&pt[a], NULL, TrainModelThread, (void *)a);
  for (a = 0; a < num_threads; a++) pthread_join(pt[a], NULL);
  free(pt);
  fprintf(stderr,"[prof] training: %.3f s\\n", prof_now()-t0);
#endif""")

# counters in training thread
s = s.replace(
"  real *neu1 = (real *)calloc(layer1_size, sizeof(real));",
"""  static volatile long long g_words_read, g_kept, g_positions, g_pairs, g_negloops, g_negskip, g_hsloops, g_sentences, g_subdrop;
  long long c_words_read=0,c_kept=0,c_positions=0,c_pairs=0,c_negloops=0,c_negskip=0,c_hsloops=0,c_sentences=0,c_subdrop=0;
  real *neu1 = (real *)calloc(layer1_size, sizeof(real));""")

s = s.replace(
"""        word = ReadWordIndex(fi);
        if (feof(fi)) break;
        if (word == -1) continue;
        word_count++;""",
"""        word = ReadWordIndex(fi);
        if (feof(fi)) break;
        if (word == -1) continue;
        word_count++; c_words_read++;""")

s = s.replace(
"""          if (ran < (next_random & 0xFFFF) / (real)65536) continue;""",
"""          if (ran < (next_random & 0xFFFF) / (real)65536) { c_subdrop++; continue; }""")

s = s.replace(
"""        sen[sentence_length] = word;
        sentence_length++;""",
"""        sen[sentence_length] = word;
        sentence_length++; c_kept++;""")

s = s.replace(
"""      sentence_position = 0;
    }""",
"""      sentence_position = 0;
      c_sentences++;
    }""")

s = s.replace(
"""    word = sen[sentence_position];
    if (word == -1) continue;""",
"""    word = sen[sentence_position];
    if (word == -1) continue;
    c_positions++;""")

# count context pairs in SG branch
s = s.replace(
"""        l1 = last_word * layer1_size;
        for (c = 0; c < layer1_size; c++) neu1e[c] = 0;""",
"""        l1 = last_word * layer1_size;
        c_pairs++;
        for (c = 0; c < layer1_size; c++) neu1e[c] = 0;""")

s = s.replace(
"""        if (negative > 0) for (d = 0; d < negative + 1; d++) {""",
"""        if (negative > 0) for (d = 0; d < negative + 1; d++) { c_negloops++;""")

s = s.replace(
"""            if (target == word) continue;
            label = 0;""",
"""            if (target == word) { c_negskip++; continue; }
            label = 0;""")

s = s.replace(
"""  fclose(fi);
  free(neu1);""",
"""  fclose(fi);
  __sync_fetch_and_add(&g_words_read,c_words_read);
  __sync_fetch_and_add(&g_kept,c_kept);
  __sync_fetch_and_add(&g_positions,c_positions);
  __sync_fetch_and_add(&g_pairs,c_pairs);
  __sync_fetch_and_add(&g_negloops,c_negloops);
  __sync_fetch_and_add(&g_negskip,c_negskip);
  __sync_fetch_and_add(&g_hsloops,c_hsloops);
  __sync_fetch_and_add(&g_sentences,c_sentences);
  __sync_fetch_and_add(&g_subdrop,c_subdrop);
  if ((long long)id==0) fprintf(stderr,
    "[prof] words_read=%lld kept=%lld subdrop=%lld sentences=%lld positions=%lld pairs=%lld negloops=%lld negskip=%lld\\n",
    g_words_read,g_kept,g_subdrop,g_sentences,g_positions,g_pairs,g_negloops,g_negskip);
  free(neu1);""")

open(p,"w").write(s)
PY
cc -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/w2v_prof bench/work/w2v_prof.c -lm -pthread
echo built
