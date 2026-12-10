#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
objdump -d --no-show-raw-insn bench/work/w2v_dbg2 > bench/work/disasm.txt 2>/dev/null || true
wc -l bench/work/disasm.txt
echo "=== instruction histogram inside TrainModelThread ==="
awk '/<_TrainModelThread>:/{f=1} f{print}' bench/work/disasm.txt \
  | grep -oE '\b(fmadd|fmla|fmul|fadd|fdiv|ldr|str|ld1|st1|ldp|stp|scvtf|fcvt|madd|msub)\b' \
  | sort | uniq -c | sort -rn
echo "=== vector (v-register) vs scalar (s-register) FP inside TrainModelThread ==="
awk '/<_TrainModelThread>:/{f=1} f{print}' bench/work/disasm.txt | grep -cE '\bv[0-9]' || true
awk '/<_TrainModelThread>:/{f=1} f{print}' bench/work/disasm.txt | grep -cE '\bs[0-9]' || true
