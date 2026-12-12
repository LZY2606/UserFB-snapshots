"""Trihedral corner test and evaluation-count accounting."""
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from gl import gauss_legendre
import proto3

R = 1.0


def corner_sdf(d1, d2, d3):
    """Union of three orthogonal halfspace solids (exterior box corner)."""
    def sdf(p):
        a = d1 + p[2]
        b = d2 + p[1]
        c = d3 + p[0]
        pos = [v for v in (a, b, c) if v > 0.0]
        if len(pos) == 3:
            return min(pos)
        if not pos:
            return -math.sqrt(a * a + b * b + c * c)
        return min(a, b, c)
    return sdf


# counting variant of spherical quad
class Counter:
    def __init__(self):
        self.n = 0


def counting_quad(sdf, x, n_dir, n_rad, n_bisect=24):
    nodes, weights = gauss_legendre(n_rad)
    dirs = proto3.fibonacci_dirs(n_dir)
    solid_angle = 4.0 * math.pi / n_dir
    cnt = Counter()

    def d_at(r, u):
        cnt.n += 1
        return sdf((x[0] + r * u[0], x[1] + r * u[1], x[2] + r * u[2]))

    total = 0.0
    for u in dirs:
        f0 = d_at(0.0, u)
        fR = d_at(R, u)
        root = None
        if (f0 <= 0.0 < fR) or (fR <= 0.0 < f0):
            a, b, fa = 0.0, R, f0
            for _ in range(n_bisect):
                m = 0.5 * (a + b)
                fm = d_at(m, u)
                if (fm <= 0.0) != (fa <= 0.0):
                    b = m
                else:
                    a, fa = m, fm
            root = 0.5 * (a + b)
        if root is None:
            inside_lo, inside_hi = (0.0, R) if f0 <= 0.0 else (None, None)
        elif f0 <= 0.0:
            inside_lo, inside_hi = 0.0, root
        else:
            inside_lo, inside_hi = root, R
        inside = (inside_hi ** 3 - inside_lo ** 3) / 3.0 if inside_lo is not None else 0.0
        w_segments = []
        if root is None:
            if f0 > 0.0:
                w_segments.append((0.0, R))
        elif f0 <= 0.0:
            if root < R:
                w_segments.append((root, R))
        elif root > 0.0:
            w_segments.append((0.0, root))
        weighted = 0.0
        for a, b in w_segments:
            half = 0.5 * (b - a)
            mid = 0.5 * (b + a)
            for gx, gw in zip(nodes, weights):
                r = mid + half * gx
                dd = d_at(r, u)
                if 0.0 < dd < R:
                    weighted += gw * proto3.w_norm(dd) * r * r
            weighted *= half
        total += inside + weighted
    return solid_angle * total, cnt.n


def main():
    # self-converge at high N for the corner
    print("=== trihedral corner, self-convergence (n_rad=8) ===")
    for d in (0.0, 0.3, 0.6, 0.9):
        sdf = corner_sdf(d, d, d)
        vals = {}
        for n in (200, 400, 800):
            vals[n], _ = counting_quad(sdf, (0, 0, 0), n, 8)
        ref = vals[800]
        print("  d=%.1f N200=%.8f(%.2e) N400=%.8f(%.2e) N800=%.8f"
              % (d, vals[200], abs(vals[200] - ref) / ref,
                 vals[400], abs(vals[400] - ref) / ref, vals[800]))

    print()
    print("=== SDF evaluation cost per near-wall node ===")
    sdf = proto3.plane_sdf(0.3)
    for n_dir, n_rad in ((128, 8), (200, 8), (256, 8)):
        _, evals = counting_quad(sdf, (0, 0, 0), n_dir, n_rad)
        print("  n_dir=%d n_rad=%d  SDF evals/node=%d (current production: 4096)"
              % (n_dir, n_rad, evals))


if __name__ == "__main__":
    main()
