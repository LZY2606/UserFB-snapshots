import glob
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid

RADIUS = 0.25
R = 0.1
MAX_D = 1.7976931348623157e308

run = sys.argv[1]
cdm = glob.glob(os.path.join(run, "Cache", "*.cdm"))[0]
g = CdmGrid(cdm)


def sphere_sdf(p):
    return math.sqrt(p[0] ** 2 + p[1] ** 2 + p[2] ** 2) - RADIUS


# dense probe of field SDF vs analytic sphere SDF in the near band
max_gap, mean_gap, n = 0.0, 0.0, 0
worst = None
for i in range(21):
    for j in range(21):
        for k in range(21):
            p = (0.15 + i * 0.01, 0.15 + j * 0.01, 0.15 + k * 0.01)
            d_exact = sphere_sdf(p)
            if abs(d_exact) > 2 * R:
                continue
            d_field = g.interpolate(0, p)
            if d_field != d_field:
                continue
            gap = abs(d_field - d_exact)
            max_gap = max(max_gap, gap)
            mean_gap += gap
            n += 1
            if gap == max_gap:
                worst = (p, d_exact, d_field)
print("sphere SDF field interpolation error over %d near-band probes:" % n)
print("  mean=%.5f max=%.5f (%.2f%% of support radius R=%.3f)" %
      (mean_gap / n, max_gap, 100 * max_gap / R, R))
if worst:
    print("  worst at %s exact=%.5f field=%.5f" % worst)
