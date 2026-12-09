#!/usr/bin/env python3
"""Compare a frost_column profile dump with a stored reference profile."""
import sys


def load(path):
    rows = {}
    with open(path) as f:
        for line in f:
            if line.startswith("t="):
                parts = line.replace("t=", "").split()
                rows[parts[0]] = [float(x) for x in parts[1:]]
    return rows


ref, got = load(sys.argv[1]), load(sys.argv[2])
missing = [k for k in ref if k not in got]
if missing:
    print(f"missing {len(missing)} report times (first {missing[0]})")
    sys.exit(1)
worst, where = 0.0, None
for k, rv in ref.items():
    for i, (x, y) in enumerate(zip(got[k], rv)):
        if abs(x - y) > worst:
            worst, where = abs(x - y), (k, i)
print(f"max |T - Tref| = {worst:.4f} C" + (f" (t={where[0]}, node {where[1]})" if where else ""))
