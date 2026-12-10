#!/usr/bin/env bash
# RSS checkpoint build to locate the high-water mark in the dirty-corpus run.
set -euo pipefail
cd "$(dirname "$0")/../.."
python3 - src/word2vec.c > bench/work/w2v_rss.c <<'PY'
import sys
s=open(sys.argv[1]).read()
s=s.replace("#include <math.h>", """#include <math.h>
#include <sys/resource.h>
static long long rss_mib(void){ struct rusage r; getrusage(RUSAGE_SELF,&r); return (long long)(r.ru_maxrss/1048576); }
#define RSS(tag) fprintf(stderr,"[rss] %-22s %lld MiB vocab=%lld hash=%d\\n",tag,rss_mib(),vocab_size,vocab_hash_size)""")
s=s.replace("  SortVocab();\n  if (debug_mode > 0) {",
"  SortVocab();\n  RSS(\"after SortVocab\");\n  if (debug_mode > 0) {")
s=s.replace("  vocab_size = 0;\n  AddWordToVocab((char *)\"</s>\");",
"  vocab_size = 0;\n  AddWordToVocab((char *)\"</s>\");\n  RSS(\"start learning\");")
# checkpoint inside learning every 400k words
s=s.replace("""    if ((debug_mode > 1) && (train_words % 100000 == 0)) {""",
"""    if ((train_words % 400000 == 0) && train_words>0) RSS("learning");
    if ((debug_mode > 1) && (train_words % 100000 == 0)) {""")
s=s.replace("  fclose(fin);\n  train_stream = (int *)realloc",
"  RSS(\"after stream build\");\n  fclose(fin);\n  train_stream = (int *)realloc")
s=s.replace("  CreateBinaryTree();\n}",
"  CreateBinaryTree();\n  RSS(\"after InitNet/tree\");\n}")
open(sys.stdout.fileno(),"w").write(s)
PY
cc -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/w2v_rss bench/work/w2v_rss.c -lm -pthread 2>/dev/null
echo built
