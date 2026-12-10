#!/usr/bin/env bash
# Disassemble the inlined UnigramLookup call site (source line ~726).
set -euo pipefail
cd "$(dirname "$0")/../.."
cc -g -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/dbg_cur src/word2vec.c -lm -pthread 2>/dev/null
objdump -d --no-show-raw-insn --source bench/work/dbg_cur > bench/work/dis_cur.txt 2>/dev/null || true
# print a window of asm around the modulo-by-1e8 magic constant
grep -n '0x5f5e100\|100000000\|UnigramLookup\|word2vec.c:72[0-9]' bench/work/dis_cur.txt | head -20
