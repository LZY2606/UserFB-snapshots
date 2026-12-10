#!/usr/bin/env bash
# Reliable function-level dynamic instruction estimate for the ORIGINAL build:
#   per-function static insn count (objdump) x PGO function-entry count.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
python3 - <<'PY'
import re, subprocess
# static instruction counts per function from the original disassembly
txt=open("bench/work/rel_o.txt").read().splitlines()
insn=re.compile(r'^\s*[0-9a-f]+:\s+[a-z][a-z0-9.]*\s')
funcs={}; cur=None
for l in txt:
    m=re.match(r'^[0-9a-f]+ <(_?[A-Za-z0-9_]+)>:',l)
    if m: cur=m.group(1).lstrip('_'); funcs.setdefault(cur,0); continue
    if cur and insn.match(l): funcs[cur]+=1
# PGO function entry counts (from earlier llvm-profdata show -all-functions, map by known order)
# re-derive by name via llvm-cov json is hard; use documented counts captured from prof_orig_full
calls={
 "ReadWord":4596790,"SearchVocab":4596779,"GetWordHash":4641949,"ReadWordIndex":4178900,
 "AddWordToVocab":38077,"VocabCompare":116140,
}
print(f"{'function':18}{'static':>8}{'calls':>12}{'dyn_est':>16}")
tot=0
for f,c in calls.items():
    s=funcs.get(f,0)
    dyn=s*c; tot+=dyn
    print(f"{f:18}{s:>8}{c:>12}{dyn:>16}")
print("subtotal I/O+hash function instructions =",tot)
print("\nall function static sizes (top 15):")
for f,s in sorted(funcs.items(),key=lambda x:-x[1])[:15]:
    print(f"  {s:6d}  {f}")
PY
