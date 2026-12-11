#!/usr/bin/env python3
"""Generate large, near-identical float samples for panic reproduction."""
import os
import random
import sys

random.seed(42)
n = 200000
outdir = sys.argv[1] if len(sys.argv) > 1 else "scratch"
os.makedirs(outdir, exist_ok=True)
base = [random.gauss(10.0, 2.0) for _ in range(n)]
with open(os.path.join(outdir, "f_a.tsv"), "w") as f:
    f.write("\n".join(map(repr, base)))
with open(os.path.join(outdir, "f_b.tsv"), "w") as f:
    extra = [random.gauss(10.0, 2.0) for _ in range(7)]
    f.write("\n".join(map(repr, base + extra)))
