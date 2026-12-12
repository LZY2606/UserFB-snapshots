"""Inspect the baseline volume map cache: value scale, near-wall profile, deep-solid value."""
import glob
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cdm import CdmGrid

HERE = os.path.dirname(os.path.abspath(__file__))
CDM = glob.glob(os.path.join(HERE, "run_baseline", "Cache", "*.cdm"))[0]

grid = CdmGrid(CDM)
R = 0.1  # support radius = 4 * particleRadius(0.025)
ball_vol = 4.0 / 3.0 * math.pi * R ** 3
print("file: %s" % os.path.basename(CDM))
print("resolution: %s, cell_size: %s" % (grid.resolution, tuple(round(c, 4) for c in grid.cell_size)))
print("n_fields: %d, n_nodes field0/1: %d/%d" %
      (grid.n_fields, len(grid.nodes[0]), len(grid.nodes[1])))
print("kernel ball volume 4/3 pi R^3 = %.8f" % ball_vol)
print()

# inverted UnitBox: interior fluid box is |x|<1, |y|<0.7, |z|<0.5; solid outside.
# Probe normal to the x=1 wall along +x at mid height.
print("probe across wall x=1 (y=0.35, z=0)")
print("x\tdist(field0)\tvol(field1)\tvol/ballVol")
for i in range(15):
    x = 0.70 + i * 0.05
    d = grid.interpolate(0, (x, 0.35, 0.0))
    v = grid.interpolate(1, (x, 0.35, 0.0))
    print("%.2f\t%.5f\t%.6f\t%.6f" % (x, d, v, v / ball_vol if v == v else float("nan")))

print()
print("deep solid probes (full volume check)")
for p in ((1.25, 0.35, 0.0), (0.0, 1.10, 0.0), (-1.25, 0.35, 0.9)):
    d = grid.interpolate(0, p)
    v = grid.interpolate(1, p)
    print("%s dist=%.4f vol=%.8f vol/ballVol=%.6f" % (p, d, v, v / ball_vol))

print()
print("far outside probe (expect 0 / NaN beyond support)")
for x in (1.5, 1.8, 2.0):
    d = grid.interpolate(0, (x, 0.35, 0.0))
    v = grid.interpolate(1, (x, 0.35, 0.0))
    print("x=%.2f dist=%.4f vol=%s" % (x, d, v))
