"""Numerical prototype: boundary volume V_B(x) for the SPlisHSPlasH cubic kernel.

Kernel support radius normalized to R = 1, smoothing length h = R/2 = 0.5.

Definition replicated from SimulatorBase::initVolumeMap (factor = 1 in 3D):
  integrand(xi) = 1                  if d(x+xi) <= 0
                  W(d(x+xi)) / W(0)  if 0 < d(x+xi) < R
                  0                  otherwise
  V_B(x) = integral over the kernel ball of integrand.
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


def W(r):
    q = r / H
    if q >= 2.0:
        return 0.0
    if q <= 1.0:
        return K * (0.5 * q ** 3 - q ** 2 + 2.0 / 3.0)
    return K * (1.0 / 6.0 * (2.0 - q) ** 3)


def w_norm(r):
    return W(r) / W0


def disk_area(z):
    if abs(z) >= R:
        return 0.0
    return PI * (R * R - z * z)


def planar_ref(d, rule):
    def integrand(xi):
        r = math.sqrt(xi[0] ** 2 + xi[1] ** 2 + xi[2] ** 2)
        if r > R:
            return 0.0
        dist = d + xi[2]
        if dist <= 0.0:
            return 1.0
        return w_norm(dist)
    return rule.integrate(integrand, (-R, -R, -R), (R, R, R)) / BALL_VOL


def sphere_ref(d, radius, rule):
    s = radius + d
    def integrand(xi):
        r = math.sqrt(xi[0] ** 2 + xi[1] ** 2 + xi[2] ** 2)
        if r > R:
            return 0.0
        inside = math.sqrt((s + xi[2]) ** 2 + xi[0] ** 2 + xi[1] ** 2) <= radius
        if inside:
            return 1.0
        dist = math.sqrt((s + xi[2]) ** 2 + xi[0] ** 2 + xi[1] ** 2) - radius
        return w_norm(dist)
    return rule.integrate(integrand, (-R, -R, -R), (R, R, R)) / BALL_VOL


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


def planar_1d(d):
    if d <= -R:
        return 1.0
    if d >= R:
        return 0.0
    t_hi = min(R, d + R)

    def weighted(t):
        return w_norm(t) * disk_area(t - d)

    extra = _gauss_1d(weighted, 0.0, H) + _gauss_1d(weighted, H, t_hi)
    return (cap_volume(d) + extra) / BALL_VOL


def planar_old(d, rule):
    def integrand(xi):
        r2 = xi[0] ** 2 + xi[1] ** 2 + xi[2] ** 2
        if r2 > R * R:
            return 0.0
        dist = d + xi[2]
        if dist <= 0.0:
            return 1.0
        if dist < R:
            return w_norm(dist)
        return 0.0
    return rule.integrate(integrand, (-R, -R, -R), (R, R, R)) / BALL_VOL


def rel_err(a, b):
    return abs(a - b) / b if b > 1e-12 else abs(a - b)


def main():
    ref_rule = TensorGauss3D(24)
    old_rule = TensorGauss3D(16)

    print("=== planar wall (R=1) ===")
    print(" d        ref(3D,n24)  1D slice   err1D       old(n16)    errOld")
    ds = [-1.15, -1.05, -1.0, -0.9, -0.6, -0.3, -0.1, 0.0,
          0.1, 0.3, 0.6, 0.9, 0.95, 1.0, 1.05]
    max1, maxold, sum1, sumold, cnt = 0.0, 0.0, 0.0, 0.0, 0
    for d in ds:
        vref = planar_ref(d, ref_rule)
        v1 = planar_1d(d)
        vold = planar_old(d, old_rule)
        e1, eo = rel_err(v1, vref), rel_err(vold, vref)
        max1, maxold = max(max1, e1), max(maxold, eo)
        if vref > 1e-6:
            sum1 += e1
            sumold += eo
            cnt += 1
        print("%6.2f  %.6f   %.6f   %.2e   %.6f   %.2e"
              % (d, vref, v1, e1, vold, eo))
    print("max rel err: 1D = %.2e, old = %.2e | mean: 1D = %.2e, old = %.2e"
          % (max1, maxold, sum1 / cnt, sumold / cnt))

    print()
    print("=== curved boundary: solid sphere (radius in support-radius units) ===")
    for rs in (20.0, 10.0, 5.0):
        print("-- sphere radius %.1f --" % rs)
        maxe = 0.0
        for d in (-0.9, -0.5, -0.2, 0.0, 0.2, 0.5, 0.9):
            vref = sphere_ref(d, rs, ref_rule)
            v1 = planar_1d(d)
            e = rel_err(v1, vref)
            maxe = max(maxe, e)
            print("  d=%5.2f ref=%.6f planar1D=%.6f err=%.2e" % (d, vref, v1, e))
        print("  max rel err vs sphere ref: %.2e" % maxe)


if __name__ == "__main__":
    main()
