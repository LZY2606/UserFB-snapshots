"""Sampled accuracy check for large caches (fine particle variant)."""
import glob
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid
from gl import gauss_legendre

BOX = (0.5, 0.35, 0.25)
R = float(sys.argv[2]) if len(sys.argv) > 2 else 0.1
BALL_VOL = 4.0 / 3.0 * math.pi * R ** 3
MAX_D = 1.7976931348623157e308
N_DIR, M, N_BI, RAD = 1000, 4, 32, 12
NODES, WGHT = gauss_legendre(RAD)


def fib(n):
    out = []
    ga = math.pi * (3 - math.sqrt(5))
    for i in range(n):
        z = 1 - 2 * (i + 0.5) / n
        rr = math.sqrt(max(0.0, 1 - z * z))
        a = ga * i
        out.append((rr * math.cos(a), rr * math.sin(a), z))
    return out


DIRS = fib(N_DIR)


def wn(d):
    if d <= 0:
        return 1.0
    q = 2 * d / R
    if q >= 2:
        return 0.0
    if q <= 1:
        return 1 - 1.5 * q * q + 0.75 * q ** 3
    return 0.25 * (2 - q) ** 3


def main():
    cdm = glob.glob(os.path.join(sys.argv[1], "Cache", "*.cdm"))[0]
    g = CdmGrid(cdm)
    dmin, dmax = g.domain_min, g.domain_max

    def sdf(p):
        q = tuple(min(max(p[a], dmin[a]), dmax[a]) for a in range(3))
        v = g.interpolate(0, q)
        return 2 * R if v != v else v

    def ref(x, d0):
        if d0 <= -R:
            return BALL_VOL
        if d0 > 2 * R:
            return 0.0
        sa = 4 * math.pi / N_DIR
        tot = 0.0
        for u in DIRS:
            smp = [sdf(tuple(x[a] + R * s / M * u[a] for a in range(3))) for s in range(M + 1)]
            roots = []
            for s in range(M):
                if (smp[s] <= 0) == (smp[s + 1] <= 0):
                    continue
                a, b, fa = R * s / M, R * (s + 1) / M, smp[s]
                for _ in range(N_BI):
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
                        for gx, gw in zip(NODES, WGHT):
                            rr = mid + half * gx
                            d = sdf(tuple(x[k] + rr * u[k] for k in range(3)))
                            if 0 < d < R:
                                ws += gw * rr * rr * wn(d)
                        ray += half * ws
                prev, inside = nxt, not inside
            tot += ray
        return sa * tot

    deep, far, core = [], [], []
    for l, v in enumerate(g.nodes[1]):
        if v == MAX_D or g.nodes[0][l] == MAX_D:
            continue
        d0 = g.nodes[0][l]
        p = g.node_position(l)
        if not all(p[a] - R >= dmin[a] and p[a] + R <= dmax[a] for a in range(3)):
            continue
        if d0 <= -R:
            deep.append(v)
        elif d0 > 2 * R:
            far.append(v)
        elif -R <= d0 <= R:
            core.append((p, d0, v))

    derr = [abs(v - BALL_VOL) / BALL_VOL for v in deep]
    print("deep: n=%d mean=%.4f%% max=%.4f%%" % (len(derr), 100 * sum(derr) / len(derr), 100 * max(derr)))
    print("far: n=%d max|v|=%.3e" % (len(far), max((abs(v) for v in far), default=0.0)))

    step = max(1, len(core) // 100)
    sample = core[::step][:100]
    errs = []
    for p, d0, v in sample:
        rv = ref(p, d0)
        if rv > 1e-10:
            errs.append(abs(v - rv) / rv)
    print("core band sample n=%d: mean=%.4f%% max=%.4f%% (target mean<=0.1%% max<=0.5%%)"
          % (len(errs), 100 * sum(errs) / len(errs), 100 * max(errs)))


if __name__ == "__main__":
    main()
