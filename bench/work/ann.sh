#!/usr/bin/env bash
# Build a dynamic retired-instruction estimate:
#   instructions per source line (from -g disassembly) x execution count (coverage)
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
# annotated disassembly with embedded source line info
objdump -d --no-show-raw-insn --source --line-numbers "$W/cv_new" > "$W/ann_new.txt" 2>/dev/null || true
objdump -d --no-show-raw-insn --source --line-numbers "$W/cv_orig" > "$W/ann_orig.txt" 2>/dev/null || true
wc -l "$W/ann_new.txt" "$W/ann_orig.txt"
grep -c 'word2vec.c:' "$W/ann_new.txt" || true
