#!/usr/bin/env bash
# Compare scalar vs vector codegen of original and new training math loops.
set -euo pipefail
cd "$(dirname "$0")/../.."
cc -g -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/dbg_orig bench/work/word2vec.orig.c -lm -pthread 2>/dev/null
objdump -d --no-show-raw-insn bench/work/dbg_orig  > bench/work/dis_orig.txt 2>/dev/null || true
objdump -d --no-show-raw-insn bench/work/w2v_dbg2 > bench/work/dis_new.txt  2>/dev/null || true
for f in dis_orig dis_new; do
  echo "===== $f TrainModelThread FP instruction mix ====="
  awk "/<_TrainModelThread>:/{f=1} f{print}" bench/work/$f.txt \
    | grep -oE '\b(fmadd|fmla|fmul|fadd|fdiv|fnmadd|fnmul|fnmsub)\b[^,]*' \
    | sed -E 's/[[:space:]]+/ /g' | awk '{print $1, $2}' | sort | uniq -c | sort -rn | head -20
done
