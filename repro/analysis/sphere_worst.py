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
M, N_BISECT = 2, 40
NODES, WEIGHTS = gauss_legendre(16)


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


def vol(x, d0, sdf, dirs):
    if d0 <= -R:
        return BALL_VOL
    if d0 > 2 * R:
        return 0.0
    sa = 4 * math.pi / len(dirs)
    tot = 0.0
    for u in dirs:
        smp = [sdf(tuple(x[a] + R * s / M * u[a] for a in range(3))) for s in range(M + 1)]
        roots = []
        for s in range(M):
            if (smp[s] <= 0) == (smp[s + 1] <= 0):
                continue
            a, b, fa = R * s / M, R * (s + 1) / M, smp[s]
            for _ in range(N_BISECT):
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
                    for gx, gw in zip(NODES, WEIGHTS):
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
        band.append((l, p, d0, v))

# pre-screen with an 800-direction reference, then converge only the worst nodes
dirs_screen = fib(800)
screened = []
for l, p, d0, v in band:
    ref = vol(p, d0, sdf, dirs_screen)
    if ref > 1e-10:
        screened.append((abs(v - ref) / ref, l, p, d0, v))
screened.sort(reverse=True)
candidates = screened[:30]

dirs_hi = fib(2400)
errs = []
for _, l, p, d0, v in candidates:
    href = vol(p, d0, sdf, dirs_hi)
    if href > 1e-10:
        errs.append((abs(v - href) / href, l, p, d0, v, href))
errs.sort(reverse=True)
print("worst 30 core-band nodes vs N=2400 same-field reference (of n=%d)" % len(band))
print("max among worst=%.4f%%" % (100 * errs[0][0]))
for e, l, p, d0, v, href in errs[:8]:
    print("  node %d pos=%s d0/R=%.2f stored=%.8f ref2400=%.8f err=%.3f%%"
          % (l, tuple(round(c, 3) for c in p), d0 / R, v, href, 100 * e))
