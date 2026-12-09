#!/usr/bin/env python3
"""Summarise a wedge_nu run: total mass drift and density extrema per snapshot.

usage: python3 setups/wedge_nu/check.py <output dir>
"""
import array, glob, os, sys

out = sys.argv[1] if len(sys.argv) > 1 else "outputs/wedge_nu"
rows = [l.split() for l in open(os.path.join(out, "monitor", "gas", "mass.dat")) if l.strip()]
m0 = float(rows[0][1])
worst = max(abs(float(r[1]) - m0) / m0 for r in rows)
print("mass t=%s %.12e  t=%s %.12e  max|dM/M|=%.3e" % (rows[0][0], m0, rows[-1][0], float(rows[-1][1]), worst))
snaps = [f for f in glob.glob(os.path.join(out, "gasdens*.dat")) if os.path.basename(f)[7:-4].isdigit()]
for f in sorted(snaps, key=lambda p: int(os.path.basename(p)[7:-4])):
    a = array.array("d")
    a.frombytes(open(f, "rb").read())
    print("%-14s min=%.4e max=%.4e" % (os.path.basename(f), min(a), max(a)))
