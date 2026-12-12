"""Cheap parameter sweep over a representative set of sphere core-band nodes.

Reference: N=1500, radial 16, M=8 (converged). Candidates mirror the C++ options.
"""
import glob
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid
from gl import gauss_legendre

R = 0.1
BALL_VOL = 4.0 / 3.0 * math.pi * R ** 3
MAX_D = 1.7976931348623157e308


def fib(count):
    out = []
    ga = math.pi * (3 - math.sqrt(5))
    for i in range(count):
        z = 1 - 2 * (i + 0.5) / count
        rr = math.sqrt(max(0.0, 1 - z * z))
        a = ga * i
        out.append((rr * math.cos(a), rr * math.sin(a), z))
    return out


def wn(d):
    if d <= 0:
        return 1.0
    q = 2 * d / R
    if q >= 2:
        return 0.0
    if q <= 1:
        return 1 - 1.5 * q * q + 0.75 * q ** 3
    return 0.25 * (2 - q) ** 3


def vol(x, d0, sdf, dirs, n_rad, m_sub):
    nodes, weights = gauss_legendre(n_rad)
    if d0 <= -R:
        return BALL_VOL
    sa = 4 * math.pi / len(dirs)
    tot = 0.0
    for u in dirs:
        smp = [sdf(tuple(x[a] + R * s / m_sub * u[a] for a in range(3))) for s in range(m_sub + 1)]
        roots = []
        for s in range(m_sub):
            if (smp[s] <= 0) == (smp[s + 1] <= 0):
                continue
            a, b, fa = R * s / m_sub, R * (s + 1) / m_sub, smp[s]
            for _ in range(32):
                m = 0.5 * (a + b)
                fm = sdf(tuple(x[k] + m * u[k] for k in range(3)))
                if (fm <= 0) == (fa <= 0):
                    a, fa = m, fm
                else:
                    b = m
            roots.append(0.5 * (a + b))
        prev, inside, ray = 0.0, smp[0] <= 0, 0.0
        for k in range(len(roots) + 1):
            nxt = roots[k] if k < len(roots) else R
            if nxt > prev:
                if inside:
                    ray += (nxt ** 3 - prev ** 3) / 3
                else:
                    half, mid = 0.5 * (nxt - prev), 0.5 * (nxt + prev)
                    ws = 0.0
                    for gx, gw in zip(nodes, weights):
                        rr = mid + half * gx
                        d = sdf(tuple(x[k] + rr * u[k] for k in range(3)))
                        if 0 < d < R:
                            ws += gw * rr * rr * wn(d)
                    ray += half * ws
            prev, inside = nxt, not inside
        tot += ray
    return sa * tot


run = sys.argv[1]
cdm = glob.glob(os.path.join(run, "Cache", "*.cdm"))[0]
g = CdmGrid(cdm)
dmin, dmax = g.domain_min, g.domain_max


def sdf(p):
    q = tuple(min(max(p[a], dmin[a]), dmax[a]) for a in range(3))
    v = g.interpolate(0, q)
    return 2 * R if v != v else v


band = []
for l, v in enumerate(g.nodes[1]):
    if v == MAX_D or g.nodes[0][l] == MAX_D:
        continue
    d0 = g.nodes[0][l]
    if not (-R <= d0 <= R):
        continue
    p = g.node_position(l)
    if all(p[a] - R >= dmin[a] and p[a] + R <= dmax[a] for a in range(3)):
        band.append((p, d0))

# evenly spread sample of 60 nodes + always include near-surface ones
sample = band[::max(1, len(band) // 60)][:60]
dirs_ref = fib(1500)
refs = [(p, d0, vol(p, d0, sdf, dirs_ref, 16, 8)) for p, d0 in sample]

print("candidate (N_dir, rad, M):  mean err   max err   rel cost units")
for nd, nr, ms in ((320, 12, 4), (200, 12, 4), (200, 12, 3), (240, 10, 4),
                  (200, 10, 4), (160, 12, 4), (240, 12, 3), (200, 16, 2)):
    dirs = fib(nd)
    errs = []
    for p, d0, href in refs:
        v = vol(p, d0, sdf, dirs, nr, ms)
        if href > 1e-10:
            errs.append(abs(v - href) / href)
    cost = nd * nr * ms
    print("  N=%4d rad=%2d M=%d   %.5f%%  %.5f%%   %d"
          % (nd, nr, ms, 100 * sum(errs) / len(errs), 100 * max(errs), cost))
