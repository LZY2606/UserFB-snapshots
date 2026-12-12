"""Spherical SDF quadrature: geometry-general high-accuracy boundary volume.

V(x) = integral over the kernel ball. In spherical coordinates about x:
  V = int_{directions u} int_0^R f(d(x + r u)) r^2 dr dOmega
For each ray the SDF root (surface crossing) is found by bisection, so the
inside indicator never crosses a quadrature cell:
  inside segment  -> analytic r^3/3
  weighted segment-> smooth 1D Gauss on W(d)/W(0)
Angular integration uses a Fibonacci sphere (equal solid angle).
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


def fibonacci_dirs(count):
    pts = []
    golden = PI * (3.0 - math.sqrt(5.0))
    for i in range(count):
        z = 1.0 - 2.0 * (i + 0.5) / count
        rr = math.sqrt(max(0.0, 1.0 - z * z))
        ang = golden * i
        pts.append((rr * math.cos(ang), rr * math.sin(ang), z))
    return pts


_rad_nodes, _rad_weights = gauss_legendre(8)


def spherical_quad(sdf, x, n_dir):
    """sdf(x) -> signed distance (negative inside solid)."""
    dirs = fibonacci_dirs(n_dir)
    solid_angle = 4.0 * PI / n_dir
    total = 0.0
    for u in dirs:
        d0 = sdf(x)
        # sample SDF along ray, find all sign crossings in [0, R] by bisection
        # classify endpoints; SDF along a ray is continuous
        def d_at(r):
            return sdf((x[0] + r * u[0], x[1] + r * u[1], x[2] + r * u[2]))

        f0 = d0
        fR = d_at(R)
        root = None
        if f0 <= 0.0 < fR or fR <= 0.0 < f0:
            a, b = 0.0, R
            fa = f0
            for _ in range(50):
                m = 0.5 * (a + b)
                fm = d_at(m)
                if (fm <= 0.0) != (fa <= 0.0):
                    b, fB = m, fm
                else:
                    a, fa = m, fm
                if b - a < 1e-12:
                    break
            root = 0.5 * (a + b)

        # inside = where d <= 0; radial integral of r^2 is (r_hi^3 - r_lo^3)/3
        if root is None:
            inside_lo, inside_hi = (0.0, R) if f0 <= 0.0 else (None, None)
        elif f0 <= 0.0:  # inside -> outside
            inside_lo, inside_hi = 0.0, root
        else:            # outside -> inside
            inside_lo, inside_hi = root, R
        inside = (inside_hi ** 3 - inside_lo ** 3) / 3.0 if inside_lo is not None else 0.0

        w_segments = []
        if root is None:
            if f0 > 0.0:
                w_segments.append((0.0, R))
        elif f0 <= 0.0:
            if root < R:
                w_segments.append((root, R))
        else:
            if root > 0.0:
                w_segments.append((0.0, root))
        weighted = 0.0
        for a, b in w_segments:
            half = 0.5 * (b - a)
            mid = 0.5 * (b + a)

            def wint(r):
                dd = d_at(r)
                return r * r * (w_norm(dd) if 0.0 < dd < R else 0.0)

            for gx, gw in zip(_rad_nodes, _rad_weights):
                weighted += gw * wint(mid + half * gx)
            weighted *= half
        total += inside + weighted
    return solid_angle * total


# ------------------------------------------------------------- geometries
def plane_sdf(d):
    return lambda p: d + p[2]


def sphere_sdf(radius, center_dist):
    # node at distance center_dist from sphere center, outside; center on +z
    def sdf(p):
        return math.sqrt(p[0] ** 2 + p[1] ** 2 + (p[2] + center_dist) ** 2) - radius
    return sdf


def wedge_sdf(d1, d2):
    """Union of two orthogonal halfspace solids (exterior box edge).

    Solid where a = d1+z <= 0 OR b = d2+y <= 0.
    """
    def sdf(p):
        a = d1 + p[2]
        b = d2 + p[1]
        if a > 0.0 and b > 0.0:
            return min(a, b)
        if a <= 0.0 and b <= 0.0:
            return -math.sqrt(a * a + b * b)
        return min(a, b)
    return sdf


# ------------------------------------------------------------- references
_g1d_nodes, _g1d_weights = gauss_legendre(32)


def _gauss_1d(fn, a, b):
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
    if d <= -R:
        return BALL_VOL
    if d >= 2.0 * R:
        return 0.0
    t_lo = max(0.0, d - R)
    t_hi = min(R, d + R)

    def weighted(t):
        return w_norm(t) * PI * (R * R - (t - d) ** 2)

    extra = 0.0
    for a, b in ((t_lo, min(H, t_hi)), (max(t_lo, H), t_hi)):
        if b > a:
            extra += _gauss_1d(weighted, a, b)
    return cap_volume(d) + extra


def rel(a, b):
    return abs(a - b) / b if b > 1e-12 else abs(a - b)


def main():
    print("=== planar: spherical quad convergence vs exact 1D ===")
    print(" d       exact        N=50        N=100       N=200       N=400")
    for d in (-0.9, -0.5, -0.2, 0.0, 0.2, 0.5, 0.9, 1.5):
        ex = planar_exact(d)
        vals = [spherical_quad(plane_sdf(d), (0, 0, 0), n) for n in (50, 100, 200, 400)]
        print("%5.2f %.8f " % (d, ex) + " ".join("%.8f(%.1e)" % (v, rel(v, ex)) for v in vals))

    print()
    print("=== sphere radius 5R: spherical quad vs analytic ray reference (proto2) ===")
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from proto2 import sphere_exact
    for rs in (20.0, 5.0):
        print("-- R_s = %.1f R --" % rs)
        for d in (-0.5, 0.0, 0.5, 0.9):
            ref = sphere_exact(d, rs)
            vals = [spherical_quad(sphere_sdf(rs, rs + d), (0, 0, 0), n) for n in (100, 200, 400)]
            print("  d=%5.2f ref=%.8f " % (d, ref) + " ".join("%.8f(%.1e)" % (v, rel(v, ref)) for v in vals))

    print()
    print("=== orthogonal wedge (box edge): spherical quad, check deep/far zoning ===")
    rule64 = TensorGauss3D(40)

    def wedge_ref(d1, d2):
        def integrand(xi):
            r2 = sum(c * c for c in xi)
            if r2 > R * R:
                return 0.0
            dist = wedge_sdf(d1, d2)(xi)
            if dist <= 0.0:
                return 1.0
            if dist < R:
                return w_norm(dist)
            return 0.0
        return rule64.integrate(integrand, (-R, -R, -R), (R, R, R))

    for d1, d2 in ((-0.5, -0.5), (0.0, 0.0), (0.3, 0.3), (0.5, 0.2), (0.9, 0.9)):
        ref = wedge_ref(d1, d2)
        v = spherical_quad(wedge_sdf(d1, d2), (0, 0, 0), 400)
        print("  d1=%.1f d2=%.1f cart40=%.8f spherical400=%.8f rel=%.2e" % (d1, d2, ref, v, rel(v, ref)))


if __name__ == "__main__":
    main()
