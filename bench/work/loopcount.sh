#!/usr/bin/env bash
# Hand-count the tight SG negative-sampling inner loops from plain disassembly.
set -euo pipefail
cd "$(dirname "$0")/../.."
cc -O3 -march=native -funroll-loops -Wno-unused-result -o bench/work/rel_o bench/work/word2vec.orig.c -lm -pthread 2>/dev/null
objdump -d --no-show-raw-insn bench/work/rel_o > bench/work/rel_o.txt 2>/dev/null
python3 - <<'PY'
import re
txt=open("bench/work/rel_o.txt").read().splitlines()
# locate TrainModelThread
s=next(i for i,l in enumerate(txt) if re.match(r'^[0-9a-f]+ <_TrainModelThread>:',l))
e=next((i for i in range(s+1,len(txt)) if re.match(r'^[0-9a-f]+ <_',txt[i])),len(txt))
body=txt[s:e]
# find tight loops: a backward branch target; report each loop's size and FP ops
insn_re=re.compile(r'^\s*[0-9a-f]+:\s+([a-z][a-z0-9.]*)(.*)$')
addr_re=re.compile(r'^\s*([0-9a-f]+):')
rows=[]
for i,l in enumerate(body):
    m=insn_re.match(l)
    if not m: continue
    op,args=m.group(1),m.group(2)
    # backward branch (loop)
    mb=re.match(r'\s*b\.[a-z]+\s+0x([0-9a-f]+)',l) or re.match(r'\s*b\s+0x([0-9a-f]+)',l)
    if mb:
        tgt=int(mb.group(1),16)
        am=addr_re.match(body[i]); cur=int(am.group(1),16) if am else None
        if cur and tgt<cur and cur-tgt<400:
            # gather instructions in [tgt,cur]
            loop=[x for x in body if addr_re.match(x) and tgt<=int(addr_re.match(x).group(1),16)<=cur]
            fp=sum(1 for x in loop if insn_re.match(x) and insn_re.match(x).group(1).startswith(('fadd','fmul','fmadd','fmla','fdiv','ldr','ldp','str','stp')))
            vfp=sum(1 for x in loop if '.4s' in x or re.search(r'\bv[0-9]',x))
            print(f"loop @0x{tgt:x}-0x{cur:x} size={len(loop)} fp/mem={fp} vector-ish={vfp}")
PY
