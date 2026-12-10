#!/usr/bin/env bash
# Dump the full SG negative-sampling region of the current binary for manual counting.
set -euo pipefail
cd "$(dirname "$0")/../.."
F=bench/work/dis_cur.txt
[ -s "$F" ] || { cc -g -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/dbg_cur src/word2vec.c -lm -pthread 2>/dev/null
  objdump -d --no-show-raw-insn --source bench/work/dbg_cur > "$F" 2>/dev/null; }
# print source-annotated lines around the SG neg block
grep -n 'word2vec.c:73[0-9]\|word2vec.c:74[0-4]' "$F" | head
