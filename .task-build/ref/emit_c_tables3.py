#!/usr/bin/env python3
# Emit C table data for the test CAVLC writer (exact h264bsd VLC codes).
import re
ns = {}
exec(open("/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/.task-build/ref/extract_runs.py").read(), ns)
tzmap = ns["tzmap"]; rbmap = ns["rbmap"]
REF = "/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/.task-build/ref"
DST = "/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/tests/sp_cavlc_tables.inc"

def pair(mp, a, b):
    r = mp.get((a, b))
    return (r[0], r[1]) if r else (0, 0)

out = ["/* Auto-generated exact CAVLC code tables for tests/sp_switch_cases.c. */"]
out.append("static const unsigned short tzCode[16][16][2] = {")
for tc in range(16):
    cells = []
    for z in range(16):
        c, l = pair(tzmap, tc, z) if tc else (0, 0)
        cells.append("{%d,%d}" % (c, l))
    out.append("  [%2d] = {%s}," % (tc, ",".join(cells)))
out.append("};")
out.append("static const unsigned short rbCode[16][16][2] = {")
for zl in range(16):
    cells = []
    for run in range(16):
        c, l = pair(rbmap, zl, run) if zl else (0, 0)
        cells.append("{%d,%d}" % (c, l))
    out.append("  [%2d] = {%s}," % (zl, ",".join(cells)))
out.append("};")

# coeff token tables from ct_table.txt, line-based
classes = []
cur_label = None; cur_rows = {}
for line in open(REF + "/ct_table.txt").read().splitlines():
    hs = line.strip()
    if hs.startswith("/*") and hs.endswith("*/"):
        if cur_label is not None:
            classes.append((cur_label, cur_rows))
        cur_label = hs[2:-2].strip(); cur_rows = {}
        continue
    mt = re.match(r"\{\s*(\d+),\s*(.*)\}\s*,?\s*$", hs)
    if mt and cur_label is not None:
        T = int(mt.group(1))
        cells = re.findall(r"\{\s*(0x[0-9A-Fa-f]+|\d+)\s*,\s*(\d+)\s*\}", mt.group(2))
        vals = [(int(c, 0), int(l)) for c, l in cells]
        while len(vals) < 4:
            vals.append((0, 0))
        cur_rows[T] = vals[:4]
if cur_label is not None:
    classes.append((cur_label, cur_rows))

assert len(classes) == 5, classes
out.append("/* ctCode[class][T][T1] = {code,len}; class 0=chromaDC,1=nC<2,2=nC<4,3=nC<8,4=nC>=8 */")
out.append("static const unsigned short ctCode[5][17][4][2] = {")
for ci, (label, rows) in enumerate(classes):
    out.append("  /* class %d %s */" % (ci, label))
    for T in range(17):
        vals = rows.get(T, [(0, 0)] * 4)
        cells = ["{%d,%d}" % v for v in vals]
        out.append("  [%d][%2d] = {%s}," % (ci, T, ",".join(cells)))
out.append("};")
open(DST, "w").write("\n".join(out) + "\n")
print("classes:", [c[0] for c in classes], "bytes:", len("\n".join(out)))
