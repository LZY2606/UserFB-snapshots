#!/usr/bin/env bash
# Build a metered copy (not shipped) that reports fixed-frequency ticks and peak RSS.
set -euo pipefail
cd "$(dirname "$0")/../.."
SRC=${1:-src/word2vec.c}
OUT=bench/work/w2v_meter
python3 - "$SRC" > bench/work/w2v_meter.c <<'PY'
import sys
s = open(sys.argv[1]).read()
s = s.replace("#include <math.h>", """#include <math.h>
#include <sys/resource.h>
static inline unsigned long long rd_ticks(void){ unsigned long long v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
static unsigned long long g_t0;""")
s = s.replace("int main(int argc, char **argv) {",
"int main(int argc, char **argv) {\n  g_t0 = rd_ticks();")
s = s.replace("  TrainModel();\n  return 0;",
"""  TrainModel();
  unsigned long long t1 = rd_ticks();
  struct rusage ru; getrusage(RUSAGE_SELF, &ru);
  fprintf(stderr, "[meter] ticks=%llu peakrss_mib=%.2f\\n", t1-g_t0, ru.ru_maxrss/1048576.0);
  return 0;""")
open(sys.stdout.fileno(),"w").write(s)
PY
cc -O3 -march=native -funroll-loops -Wno-unused-result -o "$OUT" bench/work/w2v_meter.c -lm -pthread 2>&1 | grep -v xcrun_db || true
echo built "$OUT"
