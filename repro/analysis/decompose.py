"""Decompose the remaining error at the worst sphere node into angular vs radial."""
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


def vol(x, d0, sdf, dirs, n_rad, m_sub, n_bisect):
    nodes, weights = gauss_legendre(n_rad)
    if d0 <= -R:
        return BALL_VOL
    if d0 > 2 * R:
        return 0.0
    sa = 4 * math.pi / len(dirs)
    tot = 0.0
    for u in dirs:
        smp = [sdf(tuple(x[a] + R * s / m_sub * u[a] for a in range(3))) for s in range(m_sub + 1)]
        roots = []
        for s in range(m_sub):
            if (smp[s] <= 0) == (smp[s + 1] <= 0):
                continue
            a, b, fa = R * s / m_sub, R * (s + 1) / m_sub, smp[s]
            for _ in range(n_bisect):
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


# node 4148, the worst one
l = 4148
x = g.node_position(l)
d0 = g.nodes[0][l]
stored = g.nodes[1][l]
print("node", l, "pos", x, "d0/R", round(d0 / R, 3), "stored", stored)

# converged reference: many directions, high radial order, many subintervals
ref = vol(x, d0, sdf, fib(3000), 16, 8, 50)
print("converged ref (N=3000, rad16, M=8):", ref, " stored err %.4f%%" % (100 * abs(stored - ref) / ref))

# angular convergence holding high radial quality
for nd in (200, 320, 600, 1000):
    v = vol(x, d0, sdf, fib(nd), 16, 8, 50)
    print("  angular N=%4d (rad16,M8): %.8f err vs conv %.4f%%" % (nd, v, 100 * abs(v - ref) / ref))

# radial convergence holding many directions
for nr, ms in ((8, 2), (12, 4), (12, 8), (16, 8)):
    v = vol(x, d0, sdf, fib(2000), nr, ms, 50)
    print("  radial n=%2d M=%d (N=2000): %.8f err vs conv %.4f%%" % (nr, ms, v, 100 * abs(v - ref) / ref))
