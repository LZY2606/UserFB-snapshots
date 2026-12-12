import glob
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid

cdm = glob.glob(os.path.join(HERE, "run_baseline", "Cache", "*.cdm"))[0]
g = CdmGrid(cdm)
BOX = (0.5, 0.35, 0.25)
CEN = (0.0, 0.0, 0.0)  # volume map is built in the local mesh frame (no translation)


def sdf(p):
    q = tuple(p[a] - CEN[a] for a in range(3))
    inside = all(abs(q[a]) <= BOX[a] for a in range(3))
    if inside:
        return min(BOX[a] - abs(q[a]) for a in range(3))
    dz = [max(0.0, abs(q[a]) - BOX[a]) for a in range(3)]
    return -math.sqrt(dz[0] ** 2 + dz[1] ** 2 + dz[2] ** 2)


print("domain min", g.domain_min, "max", g.domain_max)
worst = []
for l in range(len(g.nodes[1])):
    p = g.node_position(l)
    d0 = g.nodes[0][l]
    if d0 == 1.7976931348623157e308:
        continue
    de = sdf(p)
    worst.append((abs(d0 - de), l, p, d0, de))
worst.sort(reverse=True)
for e, l, p, d0, de in worst[:10]:
    print("l=%d p=%s stored=%.4f exact=%.4f" % (l, tuple(round(c, 3) for c in p), d0, de))
