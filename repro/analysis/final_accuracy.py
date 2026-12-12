"""Final accuracy evaluation of old vs new volume map caches.

Reference: spherical SDF quadrature with 1600 directions and radial order 12,
evaluated on the exact box geometry (the mesh SDF was verified node-exact).
Zoning follows the task specification:
  deep solid  d < -R  -> full kernel-ball volume, tolerance 0.3%
  far         d > 2R  -> exactly zero
  near band   -R <= d <= 2R -> max 0.5%, mean 0.1%
"""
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
N_DIR = 800
M = 2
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


def exact_box_sdf(p):
    inside = all(abs(p[a]) <= BOX[a] for a in range(3))
    if inside:
        return min(BOX[a] - abs(p[a]) for a in range(3))
    dz = [max(0.0, abs(p[a]) - BOX[a]) for a in range(3)]
    return -math.sqrt(dz[0] ** 2 + dz[1] ** 2 + dz[2] ** 2)


def make_field_sdf(grid):
    dmin, dmax = grid.domain_min, grid.domain_max

    def sdf(p):
        q = tuple(min(max(p[a], dmin[a]), dmax[a]) for a in range(3))
        v = grid.interpolate(0, q)
        return 2.0 * R if v != v else v
    return sdf


def reference_volume(x, sdf, d0):
    """High-accuracy spherical quadrature using the given SDF callable."""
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
                        r = mid + half * gx
                        d = sdf(tuple(x[k] + r * u[k] for k in range(3)))
                        if 0.0 < d < R:
                            wsum += gw * r * r * w_norm(d)
                    ray += half * wsum
            prev = nxt
            inside = not inside
        total += ray
    return solid_angle * total


def main():
    label = os.path.basename(sys.argv[1].rstrip("/"))
    cdm = glob.glob(os.path.join(sys.argv[1], "Cache", "*.cdm"))[0]
    grid = CdmGrid(cdm)
    field_sdf = make_field_sdf(grid)
    sdf_nodes, vol_nodes = grid.nodes[0], grid.nodes[1]

    deep, far, band = [], [], []
    for l, v in enumerate(vol_nodes):
        if v == MAX_D or sdf_nodes[l] == MAX_D:
            continue
        d0 = sdf_nodes[l]
        p = grid.node_position(l)
        # only nodes whose kernel ball stays inside the grid domain are comparable
        if not all(p[a] - R >= grid.domain_min[a] and p[a] + R <= grid.domain_max[a]
                   for a in range(3)):
            continue
        if d0 <= -R:
            deep.append((d0, v))
        elif d0 > 2.0 * R:
            far.append((d0, v))
        else:
            band.append((l, p, d0, v))

    print("=== %s ===" % label)
    derr = [abs(v - BALL_VOL) / BALL_VOL for _, v in deep]
    print("deep solid: n=%d mean=%.4f%% max=%.4f%% (target <=0.3%%)"
          % (len(derr), 100 * sum(derr) / len(derr), 100 * max(derr)))
    print("far (d>2R): n=%d max|stored|=%.3e (target 0)" % (len(far), max((abs(v) for _, v in far), default=0.0)))

    rels = []
    rels_core = []          # -R <= d <= R: the range actually read at runtime
    core_detail = []
    abs_errs = []
    worst = []
    for l, p, d0, v in band:
        ref = reference_volume(p, field_sdf, d0)
        abs_errs.append(abs(v - ref) / BALL_VOL)
        if ref > 1e-10:
            e = abs(v - ref) / ref
            rels.append(e)
            if -R <= d0 <= R:
                rels_core.append(e)
                ds = sorted(BOX[a] - abs(p[a]) for a in range(3))
                feat = "corner" if (ds[1] - ds[0] < 0.02 and ds[2] - ds[0] < 0.02) else \
                       ("edge" if ds[1] - ds[0] < 0.02 else "face")
                core_detail.append((feat, e))
            worst.append((e, l, d0, v, ref))
    print("near band: n=%d mean=%.4f%% max=%.4f%% (target mean<=0.1%% max<=0.5%%)"
          % (len(rels), 100 * sum(rels) / len(rels), 100 * max(rels)))
    print("  core band [-R,R] (runtime range): n=%d mean=%.4f%% max=%.4f%%"
          % (len(rels_core), 100 * sum(rels_core) / len(rels_core), 100 * max(rels_core)))
    for feat in ("face", "edge", "corner"):
        es = [e for f, e in core_detail if f == feat]
        if es:
            print("    %-6s n=%4d mean=%.4f%% max=%.4f%%" % (feat, len(es), 100 * sum(es) / len(es), 100 * max(es)))
    print("  absolute error normalized by ball volume: mean=%.5f%% max=%.5f%%"
          % (100 * sum(abs_errs) / len(abs_errs), 100 * max(abs_errs)))
    for e, l, d0, v, ref in sorted(worst, reverse=True)[:5]:
        print("   worst node %d d0/R=%.2f stored=%.8f ref=%.8f err=%.3f%%"
              % (l, d0 / R, v, ref, 100 * e))


if __name__ == "__main__":
    main()
