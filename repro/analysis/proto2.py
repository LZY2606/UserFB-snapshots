"""Convergence study for boundary volume quadrature.

References:
  planar: exact cap (analytic) + 1D Gauss on the smooth kernel-weighted part.
  sphere: spherical ray integration with bisection root on the exact sphere SDF.

Production-style candidate: analytic zoning (deep=ball vol, far=0) plus a
high-order Cartesian tensor Gauss in the near band, optionally self-normalized
by the rule's own ball-indicator mass.
"""
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gl import TensorGauss3D, gauss_legendre

PI = math.pi
R = 1.0
H = 0.5 * R
K = 1.5 / (PI * H ** 3)
W0 = K * (2.0 / 3.0)
BALL_VOL = 4.0 / 3.0 * PI * R ** 3


def w_norm(r):
    q = r / H
    if q >= 2.0:
        return 0.0
    if q <= 1.0:
        return K * (0.5 * q ** 3 - q ** 2 + 2.0 / 3.0) / W0
    return K * (1.0 / 6.0 * (2.0 - q) ** 3) / W0


# ----------------------------------------------------------- exact planar 1D
_g1d_nodes, _g1d_weights = gauss_legendre(32)


def _gauss_1d(fn, a, b):
    if b <= a:
        return 0.0
    half = 0.5 * (b - a)
    mid = 0.5 * (b + a)
    return half * sum(w * fn(mid + half * x) for x, w in zip(_g1d_nodes, _g1d_weights))


def cap_volume(d):
    if d <= -R:
        return BALL_VOL
    if d >= R:
        return 0.0
    return PI * (-R * R * d + d ** 3 / 3.0 + 2.0 * R ** 3 / 3.0)


def planar_exact(d):
    """Exact planar boundary volume (absolute volume units, normalized integrand)."""
    if d <= -R:
        return BALL_VOL
    if d >= 2.0 * R:
        return 0.0
    t_lo = max(0.0, d - R)   # t = d+z, z >= -R
    t_hi = min(R, d + R)

    def weighted(t):
        return w_norm(t) * PI * (R * R - (t - d) ** 2)

    extra = 0.0
    for a, b in ((t_lo, min(H, t_hi)), (max(t_lo, H), t_hi)):
        if b > a:
            extra += _gauss_1d(weighted, a, b)
    return cap_volume(d) + extra


# ------------------------------------------------- Cartesian Gauss candidates
def cartesian(d, n, normalize=False):
    rule = TensorGauss3D(n)

    def ball_indicator(xi):
        return 1.0 if sum(c * c for c in xi) <= R * R else 0.0

    def integrand(xi):
        r2 = sum(c * c for c in xi)
        if r2 > R * R:
            return 0.0
        dist = d + xi[2]
        if dist <= 0.0:
            return 1.0
        if dist < R:
            return w_norm(dist)
        return 0.0

    val = rule.integrate(integrand, (-R, -R, -R), (R, R, R))
    if normalize:
        q0 = rule.integrate(ball_indicator, (-R, -R, -R), (R, R, R))
        val *= BALL_VOL / q0
    return val


# --------------------------------------------- spherical ray reference (sphere)
_rad_nodes, _rad_weights = gauss_legendre(16)
_dirs = None


def fibonacci_dirs(count):
    pts = []
    golden = PI * (3.0 - math.sqrt(5.0))
    for i in range(count):
        z = 1.0 - 2.0 * (i + 0.5) / count
        r = math.sqrt(max(0.0, 1.0 - z * z))
        ang = golden * i
        pts.append((r * math.cos(ang), r * math.sin(ang), z))
    return pts


def sphere_exact(d, radius, n_dir=4000):
    """Boundary volume for a solid sphere, node at signed distance d outside.

    Ray-sphere intersection is the analytic quadratic root; radial weighted
    parts use 1D Gauss. Solid angle integration uses a Fibonacci sphere.
    """
    global _dirs
    if _dirs is None or len(_dirs) != n_dir:
        _dirs = fibonacci_dirs(n_dir)
    s = radius + d  # node-center distance
    total = 0.0

    for u in _dirs:
        # r^2 + 2 s uz r + (s^2 - rs^2) = 0
        b = s * u[2]
        disc = radius * radius - s * s * (1.0 - u[2] * u[2])
        inside_lo, inside_hi = None, None
        if disc >= 0.0:
            q = math.sqrt(disc)
            r1, r2 = -b - q, -b + q
            lo = max(0.0, r1)
            hi = min(R, r2)
            if hi > lo:
                inside_lo, inside_hi = lo, hi

        def sphere_dist(r):
            px, py, pz = r * u[0], r * u[1], s + r * u[2]
            return math.sqrt(px * px + py * py + pz * pz) - radius

        if inside_lo is None:
            inside = 0.0
            w_segments = ((0.0, R),)
        else:
            inside = (inside_hi ** 3 - inside_lo ** 3) / 3.0
            w_segments = []
            if inside_lo > 0.0:
                w_segments.append((0.0, inside_lo))
            if inside_hi < R:
                w_segments.append((inside_hi, R))

        weighted = 0.0
        for a, bnd in w_segments:
            half = 0.5 * (bnd - a)
            mid = 0.5 * (bnd + a)

            def wint(r):
                dd = sphere_dist(r)
                return r * r * (w_norm(dd) if 0.0 < dd < R else 0.0)

            for x, w in zip(_rad_nodes, _rad_weights):
                weighted += w * wint(mid + half * x)
            weighted *= half
        total += inside + weighted
    return 4.0 * PI / len(_dirs) * total


def rel(a, b):
    return abs(a - b) / b if b > 1e-12 else abs(a - b)


def main():
    print("=== planar: exact 1D vs Cartesian Gauss convergence ===")
    print(" d       exact      n16        n24        n32        n48      n32/norm")
    for d in (-1.05, -0.9, -0.5, -0.2, 0.0, 0.2, 0.5, 0.9, 1.0, 1.5, 1.95):
        ex = planar_exact(d)
        v16, v24, v32, v48 = (cartesian(d, n) for n in (16, 24, 32, 48))
        v32n = cartesian(d, 32, normalize=True)
        print("%5.2f %.8f %.8f %.8f %.8f %.8f %.8f" % (d, ex, v16, v24, v32, v48, v32n))
        print("       rel: n16 %.2e n24 %.2e n32 %.2e n48 %.2e n32norm %.2e"
              % (rel(v16, ex), rel(v24, ex), rel(v32, ex), rel(v48, ex), rel(v32n, ex)))

    print()
    print("=== deep solid bias of the raw Cartesian rule (d=-1.1) ===")
    for n in (16, 24, 32, 48, 64):
        print("  n=%d ball mass rel err %.4f%%" % (n, 100 * rel(cartesian(-1.1, n), BALL_VOL)))

    print()
    print("=== sphere: planar approximation vs true spherical boundary volume ===")
    for rs in (20.0, 10.0, 5.0, 3.0):
        print("-- sphere radius %.1f R --" % rs)
        worst = 0.0
        for d in (-0.9, -0.5, -0.2, 0.0, 0.2, 0.5, 0.9):
            true_v = sphere_exact(d, rs)
            plan_v = planar_exact(d)
            e = rel(plan_v, true_v)
            worst = max(worst, e)
            print("  d=%5.2f true=%.8f planar=%.8f err=%.3f%%" % (d, true_v, plan_v, 100 * e))
        print("  worst planar error: %.3f%%" % (100 * worst))


if __name__ == "__main__":
    main()
