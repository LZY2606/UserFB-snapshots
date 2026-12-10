#!/usr/bin/env bash
# Count static instructions in the SG negative-sampling inner loops (the shared math floor).
set -euo pipefail
cd "$(dirname "$0")/../.."
cc -g -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/dbg_cur src/word2vec.c -lm -pthread 2>/dev/null
objdump -d --no-show-raw-insn bench/work/dbg_cur > bench/work/dcur_plain.txt 2>/dev/null
python3 - <<'PY'
import re
lines=open("bench/work/dcur_plain.txt").read().splitlines()
# find TrainModelThread span
start=next(i for i,l in enumerate(lines) if re.match(r'^[0-9a-f]+ <_TrainModelThread>:',l))
# next symbol after start
end=next((i for i in range(start+1,len(lines)) if re.match(r'^[0-9a-f]+ <_',lines[i])),len(lines))
body=lines[start:end]
insn=re.compile(r'^\s*[0-9a-f]+:\s+([a-z][a-z0-9.]*)\s')
ops={}
for l in body:
    m=insn.match(l)
    if m: ops[m.group(1)]=ops.get(m.group(1),0)+1
total=sum(ops.values())
print("static instructions in TrainModelThread:",total)
for k,v in sorted(ops.items(),key=lambda x:-x[1])[:20]:
    print(f"  {v:5d}  {k}")
PY
