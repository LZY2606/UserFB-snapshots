"""Node-by-node validation: C++ cache values vs a Python replica of the exact
C++ spherical algorithm (same 200 directions, M=2, 24 bisections, radial order 8,
domain clipping), both evaluated on the stored tri-cubic SDF field.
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
MAX_D = 1.7976931348623157e308
N_DIR = 200
M = 2
N_BISECT = 24
RAD_ORDER = 8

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
H = 0.5 * R


def w_norm(dist):
    if dist <= 0.0:
        return 1.0
    q = 2.0 * dist / R
    if q >= 2.0:
        return 0.0
    if q <= 1.0:
        return 1.0 - 1.5 * q * q + 0.75 * q * q * q
    return 0.25 * (2.0 - q) ** 3


def py_boundary_volume(grid, x):
    dist_x = grid.interpolate(0, x)
    if dist_x > 2.0 * R:
        return 0.0
    ball = 4.0 / 3.0 * math.pi * R ** 3
    if dist_x <= -R:
        return ball

    dmin, dmax = grid.domain_min, grid.domain_max

    def sd(p):
        q = tuple(min(max(p[a], dmin[a]), dmax[a]) for a in range(3))
        v = grid.interpolate(0, q)
        if v != v:  # NaN from invalid cell
            return 2.0 * R
        return v

    solid_angle = 4.0 * math.pi / N_DIR
    total = 0.0
    for u in DIRS:
        samples = [sd(tuple(x[a] + R * s / M * u[a] for a in range(3))) for s in range(M + 1)]
        roots = []
        for s in range(M):
            if (samples[s] <= 0.0) == (samples[s + 1] <= 0.0):
                continue
            a, b = R * s / M, R * (s + 1) / M
            fa = samples[s]
            for _ in range(N_BISECT):
                m = 0.5 * (a + b)
                fm = sd(tuple(x[k] + m * u[k] for k in range(3)))
                if (fm <= 0.0) == (fa <= 0.0):
                    a, fa = m, fm
                else:
                    b = m
            root = 0.5 * (a + b)
            if not roots or root - roots[-1] > 1e-12 * R:
                roots.append(root)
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
                        d = sd(tuple(x[k] + r * u[k] for k in range(3)))
                        if 0.0 < d < R:
                            wsum += gw * r * r * w_norm(d)
                    ray += half * wsum
            prev = nxt
            inside = not inside
        total += ray
    return solid_angle * total


def main():
    run = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "run_new")
    cdm = glob.glob(os.path.join(run, "Cache", "*.cdm"))[0]
    grid = CdmGrid(cdm)
    sdf_nodes, vol_nodes = grid.nodes[0], grid.nodes[1]

    max_abs, max_rel, worst = 0.0, 0.0, None
    checked = 0
    band = []
    for l, v_cpp in enumerate(vol_nodes):
        if v_cpp == MAX_D or sdf_nodes[l] == MAX_D:
            continue
        d0 = sdf_nodes[l]
        if not (-R < d0 <= 2.0 * R):
            continue
        band.append((l, d0, v_cpp))

    for l, d0, v_cpp in band[:300]:
        x = grid.node_position(l)
        v_py = py_boundary_volume(grid, x)
        checked += 1
        diff = abs(v_cpp - v_py)
        if diff > max_abs:
            max_abs, worst = diff, (l, x, d0, v_cpp, v_py)
        if v_py > 1e-9:
            max_rel = max(max_rel, diff / v_py)
    print("checked %d band nodes; max abs diff C++ vs Python replica = %.3e, max rel = %.3e"
          % (checked, max_abs, max_rel))
    if worst:
        l, x, d0, vc, vp = worst
        print("worst node %d at %s d0=%.5f C++=%.8f Python=%.8f" % (l, x, d0, vc, vp))


if __name__ == "__main__":
    main()
