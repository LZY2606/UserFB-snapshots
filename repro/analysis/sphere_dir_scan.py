"""Direction-count scan on the sphere obstacle: how many rays are needed to
drive the worst core-band error below 0.5%? Reference uses the same stored SDF
field, with a high radial order, so only angular resolution is varied.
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
RAD_ORDER = 12
_rad_nodes, _rad_weights = gauss_legendre(RAD_ORDER)
M, N_BISECT = 2, 32


def fibonacci_dirs(count):
    pts = []
    golden = math.pi * (3.0 - math.sqrt(5.0))
    for i in range(count):
        z = 1.0 - 2.0 * (i + 0.5) / count
        rr = math.sqrt(max(0.0, 1.0 - z * z))
        ang = golden * i
        pts.append((rr * math.cos(ang), rr * math.sin(ang), z))
    return pts


def w_norm(dist):
    if dist <= 0.0:
        return 1.0
    q = 2.0 * dist / R
    if q >= 2.0:
        return 0.0
    if q <= 1.0:
        return 1.0 - 1.5 * q * q + 0.75 * q * q * q
    return 0.25 * (2.0 - q) ** 3


def ref_volume(x, d0, sdf, dirs):
    if d0 <= -R:
        return BALL_VOL
    if d0 > 2 * R:
        return 0.0
    sa = 4.0 * math.pi / len(dirs)
    total = 0.0
    for u in dirs:
        samples = [sdf(tuple(x[a] + R * s / M * u[a] for a in range(3))) for s in range(M + 1)]
        roots = []
        for s in range(M):
            if (samples[s] <= 0.0) == (samples[s + 1] <= 0.0):
                continue
            a, b, fa = R * s / M, R * (s + 1) / M, samples[s]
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
                        if 0 < d < R:
                            wsum += gw * rr * rr * w_norm(d)
                    ray += half * wsum
            prev, inside = nxt, not inside
        total += ray
    return sa * total


def main():
    run = sys.argv[1]
    cdm = glob.glob(os.path.join(run, "Cache", "*.cdm"))[0]
    grid = CdmGrid(cdm)
    dmin, dmax = grid.domain_min, grid.domain_max

    def sdf(p):
        q = tuple(min(max(p[a], dmin[a]), dmax[a]) for a in range(3))
        v = grid.interpolate(0, q)
        return 2 * R if v != v else v

    band = []
    for l, v in enumerate(grid.nodes[1]):
        if v == MAX_D or grid.nodes[0][l] == MAX_D:
            continue
        d0 = grid.nodes[0][l]
        if not (-R <= d0 <= R):
            continue
        p = grid.node_position(l)
        if all(p[a] - R >= dmin[a] and p[a] + R <= dmax[a] for a in range(3)):
            band.append((p, d0, v))
    print("core-band nodes:", len(band))

    # self-converged reference at high angular resolution
    dirs_hi = fibonacci_dirs(1600)
    hi_refs = [(p, d0, v, ref_volume(p, d0, sdf, dirs_hi)) for p, d0, v in band]
    for n_dir in (100, 200, 300, 400):
        dirs = fibonacci_dirs(n_dir)
        errs = []
        for p, d0, v, _ in hi_refs:
            rv = ref_volume(p, d0, sdf, dirs)
            # compare the N_dir rule to the converged rule, isolating angular error
            if rv > 1e-10:
                errs.append(abs(rv - ref_volume(p, d0, sdf, dirs_hi)) / rv)
        print("N_dir=%4d angular self-error: mean=%.4f%% max=%.4f%%"
              % (n_dir, 100 * sum(errs) / len(errs), 100 * max(errs)))

    # actual stored cache vs converged reference
    errs = [abs(v - href) / href for _, _, v, href in hi_refs if href > 1e-10]
    print("stored C++ (N=200) vs N=1600 reference: mean=%.4f%% max=%.4f%%"
          % (100 * sum(errs) / len(errs), 100 * max(errs)))


if __name__ == "__main__":
    main()
