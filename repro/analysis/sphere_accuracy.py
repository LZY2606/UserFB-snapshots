"""Accuracy check for the sphere obstacle cache against an analytic sphere SDF.

Sphere mesh is a unit sphere scaled by 0.25, centered at the origin, so the local
frame has radius 0.25 and an exact SDF d(p) = |p| - 0.25 (negative inside).
"""
import glob
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid
from gl import gauss_legendre

RADIUS = 0.25
R = 0.1
BALL_VOL = 4.0 / 3.0 * math.pi * R ** 3
MAX_D = 1.7976931348623157e308
N_DIR = 1200
M = 4
N_BISECT = 32
RAD_ORDER = 12

_rad_nodes, _rad_weights = gauss_legendre(RAD_ORDER)


def fibonacci_dirs(count):
    pts = []
    golden = math.pi * (3.0 - math.sqrt(5.0))
    for i in range(count):
        z = 1.0 - 2.0 * (i + 0.5) / count
        rr = math.sqrt(max(0.0, 1.0 - z * z))
        ang = golden * i
        pts.append((rr * math.cos(ang), rr * math.sin(ang), z))
    return pts


DIRS = fibonacci_dirs(N_DIR)


def w_norm(dist):
    if dist <= 0.0:
        return 1.0
    q = 2.0 * dist / R
    if q >= 2.0:
        return 0.0
    if q <= 1.0:
        return 1.0 - 1.5 * q * q + 0.75 * q * q * q
    return 0.25 * (2.0 - q) ** 3


def sphere_sdf(p):
    return math.sqrt(p[0] ** 2 + p[1] ** 2 + p[2] ** 2) - RADIUS


def make_field_sdf(grid):
    dmin, dmax = grid.domain_min, grid.domain_max

    def sdf(p):
        q = tuple(min(max(p[a], dmin[a]), dmax[a]) for a in range(3))
        v = grid.interpolate(0, q)
        return 2.0 * R if v != v else v
    return sdf


def reference_volume(x, d0, sdf):
    if d0 > 2.0 * R:
        return 0.0
    if d0 <= -R:
        return BALL_VOL
    solid_angle = 4.0 * math.pi / N_DIR
    total = 0.0
    for u in DIRS:
        samples = [sdf(tuple(x[a] + R * s / M * u[a] for a in range(3)))
                   for s in range(M + 1)]
        roots = []
        for s in range(M):
            if (samples[s] <= 0.0) == (samples[s + 1] <= 0.0):
                continue
            a, b = R * s / M, R * (s + 1) / M
            fa = samples[s]
            for _ in range(N_BISECT):
                m = 0.5 * (a + b)
                fm = sdf(tuple(x[k] + m * u[k] for k in range(3)))
                if (fm <= 0.0) == (fa <= 0.0):
                    a, fa = m, fm
                else:
                    b = m
            roots.append(0.5 * (a + b))
        prev, inside, ray = 0.0, samples[0] <= 0.0, 0.0
        for k in range(len(roots) + 1):
            nxt = roots[k] if k < len(roots) else R
            if nxt > prev:
                if inside:
                    ray += (nxt ** 3 - prev ** 3) / 3.0
                else:
                    half, mid = 0.5 * (nxt - prev), 0.5 * (nxt + prev)
                    wsum = 0.0
                    for gx, gw in zip(_rad_nodes, _rad_weights):
                        rr = mid + half * gx
                        d = sdf(tuple(x[k] + rr * u[k] for k in range(3)))
                        if 0.0 < d < R:
                            wsum += gw * rr * rr * w_norm(d)
                    ray += half * wsum
            prev = nxt
            inside = not inside
        total += ray
    return solid_angle * total


def main():
    run = sys.argv[1]
    cdm = glob.glob(os.path.join(run, "Cache", "*.cdm"))[0]
    grid = CdmGrid(cdm)
    field_sdf = make_field_sdf(grid)
    sdf_nodes, vol_nodes = grid.nodes[0], grid.nodes[1]

    deep, far, band = [], [], []
    for l, v in enumerate(vol_nodes):
        if v == MAX_D or sdf_nodes[l] == MAX_D:
            continue
        d0 = sdf_nodes[l]
        p = grid.node_position(l)
        if not all(p[a] - R >= grid.domain_min[a] and p[a] + R <= grid.domain_max[a]
                   for a in range(3)):
            continue
        if d0 <= -R:
            deep.append((d0, v))
        elif d0 > 2.0 * R:
            far.append((d0, v))
        else:
            band.append((l, p, d0, v))

    print("=== %s (sphere obstacle) ===" % os.path.basename(run.rstrip("/")))
    derr = [abs(v - BALL_VOL) / BALL_VOL for _, v in deep]
    print("deep solid: n=%d mean=%.4f%% max=%.4f%% (target <=0.3%%)"
          % (len(derr), 100 * sum(derr) / len(derr), 100 * max(derr)))
    print("far (d>2R): n=%d max|stored|=%.3e" % (len(far), max((abs(v) for _, v in far), default=0.0)))

    rels, core, abs_errs = [], [], []
    for l, p, d0, v in band:
        ref = reference_volume(p, d0, field_sdf)
        abs_errs.append(abs(v - ref) / BALL_VOL)
        if ref > 1e-10:
            e = abs(v - ref) / ref
            rels.append(e)
            if -R <= d0 <= R:
                core.append(e)
    print("near band: n=%d mean=%.4f%% max=%.4f%%"
          % (len(rels), 100 * sum(rels) / len(rels), 100 * max(rels)))
    print("  core [-R,R]: n=%d mean=%.4f%% max=%.4f%% (target mean<=0.1%% max<=0.5%%)"
          % (len(core), 100 * sum(core) / len(core), 100 * max(core)))
    print("  absolute err / ball vol: mean=%.5f%% max=%.5f%%"
          % (100 * sum(abs_errs) / len(abs_errs), 100 * max(abs_errs)))


if __name__ == "__main__":
    main()
