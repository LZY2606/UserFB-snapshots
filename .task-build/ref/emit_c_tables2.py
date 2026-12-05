#!/usr/bin/env python3
# Emit C table data for the test CAVLC writer (exact h264bsd VLC codes).
import re
ns = {}
exec(open("/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/.task-build/ref/extract_runs.py").read(), ns)
tzmap = ns["tzmap"]; rbmap = ns["rbmap"]

def pair(mp, a, b):
    r = mp.get((a,b))
    return (r[0], r[1]) if r else (0,0)

out = []
out.append("/* Auto-generated exact CAVLC code tables (dev extraction). */")
out.append("static const unsigned short tzCode[16][16][2] = {")
for tc in range(16):
    cells = []
    for z in range(16):
        c,l = pair(tzmap,tc,z) if tc else (0,0)
        cells.append("{%d,%d}" % (c,l))
    out.append("  [%2d] = {%s}," % (tc, ",".join(cells)))
out.append("};")
out.append("static const unsigned short rbCode[16][16][2] = {")
for zl in range(16):
    cells = []
    for run in range(16):
        c,l = pair(rbmap,zl,run) if zl else (0,0)
        cells.append("{%d,%d}" % (c,l))
    out.append("  [%2d] = {%s}," % (zl, ",".join(cells)))
out.append("};")

# coeff token tables from ct_table.txt (5 classes)
ct = open("/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/.task-build/ref/ct_table.txt").read()
# parse blocks per class in order
blocks = re.split(r"/\* ([^*]+) \*/", ct)
# blocks: [pre, label1, body1, label2, body2, ...]
classes = []
for i in range(1, len(blocks), 2):
    label = blocks[i]; body = blocks[i+1]
rows = {}
for line in body.splitlines():
    mt = re.match(r"\s*\{\s*(\d+),\s*(.*)\}\s*,?\s*$", line)
    if not mt:
        continue
    T = int(mt.group(1))
    cells = re.findall(r"\{\s*(0x[0-9A-Fa-f]+|\d+)\s*,\s*(\d+)\s*\}", mt.group(2))
    vals = [(int(c, 0), int(l)) for c, l in cells]
    while len(vals) < 4:
        vals.append((0, 0))
    rows[T] = vals[:4]
classes.append((label, rows))
out.append("/* ctCode[class][T][T1] = {code,len}; class 0=chromaDC,1=nC<2,2=nC<4,3=nC<8,4=nC>=8 */")
out.append("static const unsigned short ctCode[5][17][4][2] = {")
for ci,(label,rows) in enumerate(classes):
    out.append("  /* class %d %s */" % (ci, label))
    for T in range(17):
        vals = rows.get(T, [(0,0)]*4)
        cells = ["{%d,%d}" % v for v in vals]
        out.append("  [%d][%2d] = {%s}," % (ci,T,",".join(cells)))
out.append("};")
open("/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/tests/sp_cavlc_tables.inc","w").write("\n".join(out)+"\n")
print("classes:", [c[0] for c in classes], "bytes:", len("\n".join(out)))
