#!/usr/bin/env bash
# Phase-level metered build: ticks for vocab / net / table / training / output.
set -euo pipefail
cd "$(dirname "$0")/../.."
SRC=${1:-src/word2vec.c}
python3 - "$SRC" > bench/work/w2v_phase.c <<'PY'
import sys
s = open(sys.argv[1]).read()
s = s.replace("#include <math.h>", """#include <math.h>
#include <sys/resource.h>
static inline unsigned long long rd_ticks(void){ unsigned long long v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
static unsigned long long g_phase;
#define PHASE_TICK(name) do{ unsigned long long _n=rd_ticks(); fprintf(stderr,"[phase] %-14s %llu ticks (%.3f ms)\\n", name, _n-g_phase, (_n-g_phase)/24000000.0*1000.0); g_phase=_n;}while(0)""")
s = s.replace("void TrainModel() {",
"""void TrainModel() {
  g_phase = rd_ticks();""")
s = s.replace("  if (read_vocab_file[0] != 0) ReadVocab(); else LearnVocabFromTrainFile();",
"""  if (read_vocab_file[0] != 0) ReadVocab(); else LearnVocabFromTrainFile();
  PHASE_TICK("learnvocab");""")
s = s.replace("  InitNet();\n  if (negative > 0) InitUnigramTable();",
"""  InitNet();
  PHASE_TICK("initnet");
  if (negative > 0) InitUnigramTable();
  PHASE_TICK("unigram");""")
s = s.replace("  for (a = 0; a < num_threads; a++) pthread_join(pt[a], NULL);\n  free(pt);",
"""  for (a = 0; a < num_threads; a++) pthread_join(pt[a], NULL);
  free(pt);
  PHASE_TICK("training");""")
s = s.replace("  fclose(fo);\n}",
"""  fclose(fo);
  PHASE_TICK("save");
  struct rusage ru; getrusage(RUSAGE_SELF, &ru);
  fprintf(stderr, "[phase] peakrss_mib=%.2f\\n", ru.ru_maxrss/1048576.0);
}""")
open(sys.stdout.fileno(),"w").write(s)
PY
cc -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/w2v_phase bench/work/w2v_phase.c -lm -pthread 2>&1 | grep -v xcrun_db || true
echo built
