#!/usr/bin/env python3
# Emit C initializer tables for the test CAVLC writer from the exact
# h264bsd decoder VLC tables (via brute-force codeword recovery).
import re
exec(open("/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/.task-build/ref/extract_runs.py").read())

def cz(mp, a, b):
    r = mp.get((a,b))
    if not r: return "{0,0}"
    return "{%d,%d}" % (r[0], r[1])

lines = ["static const CtCode tzCode[16][16] = {"]
for tc in range(0,16):
    cells = []
    for z in range(0,16):
        if tc == 0:
            cells.append("{0,0}")
        else:
            cells.append(cz(tzmap, tc, z))
    lines.append("  [%2d] = { %s }," % (tc, " ".join(cells)))
lines.append("};")
lines.append("")
lines.append("static const CtCode rbCode[16][16] = {")
for zl in range(0,16):
    cells = []
    for run in range(0,16):
        if zl == 0:
            cells.append("{0,0}")
        else:
            cells.append(cz(rbmap, zl, run))
    lines.append("  [%2d] = { %s }," % (zl, " ".join(cells)))
lines.append("};")
open("/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/.task-build/ref/cavlc_tables.inc","w").write("\n".join(lines))
print("written", len("\n".join(lines)), "bytes")
