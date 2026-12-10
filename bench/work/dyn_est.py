#!/usr/bin/env python3 -I
"""Estimate dynamic retired instructions: per-line static insn count (objdump -dlS)
   multiplied by per-line execution count (llvm-cov coverage)."""
import json, re, sys

ann_path, cov_path = sys.argv[1], sys.argv[2]

# coverage line counts
d = json.load(open(cov_path))
segs = d["data"][0]["files"][0]["segments"]
line_count = {}
for ln, col, cnt, isreg, hasCount, isGap in segs:
    if hasCount and not isGap:
        line_count[ln] = max(line_count.get(ln, 0), cnt)

# parse annotated disassembly: attribute real instructions to the current src line
insn_re = re.compile(r'^\s*[0-9a-f]+:\s+[a-z][a-z0-9.]*\s')
dir_re = re.compile(r':(\d+)\s*$')
cur = None
per_line_insns = {}
in_text = False
for raw in open(ann_path, errors="replace"):
    line = raw.rstrip("\n")
    if re.match(r'^[0-9a-f]+ <', line):      # symbol label
        in_text = True
        cur = None
        continue
    m = re.search(r'\.c:(\d+)\b', line)
    if m and line.lstrip().startswith(';'):
        cur = int(m.group(1))
        continue
    if in_text and cur is not None and insn_re.match(line):
        per_line_insns[cur] = per_line_insns.get(cur, 0) + 1

total = 0
weighted = 0
detail = []
for ln, nins in per_line_insns.items():
    cnt = line_count.get(ln, 0)
    dyn = nins * cnt
    weighted += dyn
    detail.append((dyn, ln, nins, cnt))

detail.sort(reverse=True)
print(f"{'dyn_est':>14} {'line':>5} {'static':>7} {'exec':>12}")
for dyn, ln, nins, cnt in detail[:25]:
    print(f"{dyn:>14} {ln:>5} {nins:>7} {cnt:>12}")
print("ESTIMATED DYNAMIC INSTRUCTIONS =", weighted)
