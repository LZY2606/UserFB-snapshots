"""Diagnose whether remaining face error comes from SDF field interpolation."""
import glob
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid

BOX = (0.5, 0.35, 0.25)
R = 0.1
MAX_D = 1.7976931348623157e308

run = sys.argv[1]
cdm = glob.glob(os.path.join(run, "Cache", "*.cdm"))[0]
g = CdmGrid(cdm)


def exact_box_sdf(p):
    inside = all(abs(p[a]) <= BOX[a] for a in range(3))
    if inside:
        return min(BOX[a] - abs(p[a]) for a in range(3))
    dz = [max(0.0, abs(p[a]) - BOX[a]) for a in range(3)]
    return -math.sqrt(dz[0] ** 2 + dz[1] ** 2 + dz[2] ** 2)


# find face nodes in the core band with large exact-vs-stored SDF gap
worst = []
for l, v in enumerate(g.nodes[1]):
    if v == MAX_D or g.nodes[0][l] == MAX_D:
        continue
    d0 = g.nodes[0][l]
    if not (-R <= d0 <= R):
        continue
    p = g.node_position(l)
    ds = sorted(BOX[a] - abs(p[a]) for a in range(3))
    if ds[1] - ds[0] < 0.05:
        continue  # not a clean face
    gap = abs(g.interpolate(0, p) - exact_box_sdf(p))
    worst.append((gap, l, p, d0))
worst.sort(reverse=True)
for gap, l, p, d0 in worst[:6]:
    print("node %d pos=%s d0coeff=%.5f exactSDF=%.5f fieldSDF=%.5f gap=%.5f (%.1f%% of R)"
          % (l, tuple(round(c, 3) for c in p), d0, exact_box_sdf(p), g.interpolate(0, p), gap, 100 * gap / R))

# global SDF field interpolation error over a dense probe near a face
print("\ndense SDF interpolation error across the x=0.5 wall:")
max_gap = 0.0
for i in range(41):
    x = 0.30 + i * 0.01
    p = (x, 0.0, 0.0)
    max_gap = max(max_gap, abs(g.interpolate(0, p) - exact_box_sdf(p)))
print("  max |field SDF - exact SDF| = %.5f (%.2f%% of R)" % (max_gap, 100 * max_gap / R))
