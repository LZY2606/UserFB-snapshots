"""Baseline volume map accuracy vs an exact-geometry, high-order 3D reference.

Reference definition (the task's high-precision reference):
  same integrand as the builder, but distances use the exact box SDF and the
  integration is a 32^3 tensor Gauss rule (vs 16^3 in production).
Nodes whose kernel ball reaches outside the grid domain are reported separately:
the production builder cannot see the SDF there, so they are not representative.
"""
import glob
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid
from gl import TensorGauss3D, gauss_legendre

BOX = (0.5, 0.35, 0.25)
R = 0.1
BALL_VOL = 4.0 / 3.0 * math.pi * R ** 3
H = 0.5 * R
K_KERNEL = 1.5 / (math.pi * H ** 3)
W0 = K_KERNEL * 2.0 / 3.0
MAX_D = 1.7976931348623157e308


def w_norm(r):
    q = r / H
    if q >= 2.0:
        return 0.0
    if q <= 1.0:
        return K_KERNEL * (0.5 * q ** 3 - q ** 2 + 2.0 / 3.0) / W0
    return K_KERNEL * (1.0 / 6.0 * (2.0 - q) ** 3) / W0


def box_sdf(p):
    inside = all(abs(p[a]) <= BOX[a] for a in range(3))
    if inside:
        return min(BOX[a] - abs(p[a]) for a in range(3))
    dz = [max(0.0, abs(p[a]) - BOX[a]) for a in range(3)]
    return -math.sqrt(dz[0] ** 2 + dz[1] ** 2 + dz[2] ** 2)


def feature(p):
    """Strict classification: 'face' only if the kernel ball cannot reach another face."""
    ds = sorted(BOX[a] - abs(p[a]) for a in range(3))
    if ds[1] - ds[0] < 0.02 and ds[2] - ds[0] < 0.02:
        return "corner"
    if ds[1] - ds[0] < 0.02:
        return "edge"
    if ds[1] > 2.0 * R:
        return "face"
    return "edge"  # near a face but the ball reaches a second face


def in_domain_margin(grid, p, margin):
    return all(p[a] - margin >= grid.domain_min[a] and
               p[a] + margin <= grid.domain_max[a] for a in range(3))


_ref_rule = TensorGauss3D(32)
_old_rule = TensorGauss3D(16)

# 1D analytic planar reference (exact cap + high-order 1D Gauss)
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
    return math.pi * (-R * R * d + d ** 3 / 3.0 + 2.0 * R ** 3 / 3.0)


def planar_ref(d):
    if d <= -R:
        return BALL_VOL
    if d >= R:
        return 0.0
    t_hi = min(R, d + R)

    def weighted(t):
        return w_norm(t) * math.pi * (R * R - (t - d) ** 2)

    return cap_volume(d) + _gauss_1d(weighted, 0.0, H) + _gauss_1d(weighted, H, t_hi)


def reference(center, rule):
    def integrand(xi):
        r2 = sum(c * c for c in xi)
        if r2 > R * R:
            return 0.0
        dist = box_sdf(tuple(center[a] + xi[a] for a in range(3)))
        if dist <= 0.0:
            return 1.0
        if dist < R:
            return w_norm(dist)
        return 0.0
    return rule.integrate(integrand, (-R, -R, -R), (R, R, R))


def main():
    run_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "run_baseline")
    cdm = glob.glob(os.path.join(run_dir, "Cache", "*.cdm"))[0]
    label = os.path.basename(run_dir)
    grid = CdmGrid(cdm)
    sdf_nodes, vol_nodes = grid.nodes[0], grid.nodes[1]

    deep_ok, deep_clip, band, far = [], [], [], []
    for l, v in enumerate(vol_nodes):
        if v == MAX_D or sdf_nodes[l] == MAX_D:
            continue
        d0 = sdf_nodes[l]
        p = grid.node_position(l)
        if d0 < -R:
            (deep_ok if in_domain_margin(grid, p, R) else deep_clip).append((l, p, d0, v))
        elif d0 > 2.0 * R:
            far.append((l, d0, v))
        else:
            band.append((l, p, d0, v))

    print("run: %s" % label)
    print("counts: deep(interior)=%d deep(domain-clipped)=%d band=%d far=%d"
          % (len(deep_ok), len(deep_clip), len(band), len(far)))

    errs = [abs(v - BALL_VOL) / BALL_VOL for _, _, _, v in deep_ok]
    print("\nDEEP SOLID, interior nodes (n=%d), target %.8f:" % (len(deep_ok), BALL_VOL))
    print("  mean rel err %.4f%%  max rel err %.4f%%" %
          (100 * sum(errs) / len(errs), 100 * max(errs)))
    clip_errs = [abs(v - BALL_VOL) / BALL_VOL for _, _, _, v in deep_clip]
    if clip_errs:
        print("  domain-clipped deep nodes (n=%d): mean %.2f%% max %.2f%% (builder cannot see SDF past domain)"
              % (len(clip_errs), 100 * sum(clip_errs) / len(clip_errs), 100 * max(clip_errs)))

    nz = max((abs(v) for _, _, v in far), default=0.0)
    print("\nFAR (d0>2R): n=%d, max |stored| = %.3e" % (len(far), nz))

    print("\nNEAR BAND: reference per feature type")
    face_err, face_old = [], []
    edge_err, corner_err = [], []
    edge_old, corner_old = [], []
    edge_samples, corner_samples, face_old_samples = [], [], []
    for l, p, d0, v_stored in band:
        f = feature(p)
        if f == "face":
            ref = planar_ref(d0)
            if ref > 1e-10:
                face_err.append(abs(v_stored - ref) / ref)
            if len(face_old_samples) < 40:
                face_old_samples.append((p, ref))
        elif len(edge_samples) < 40:
            edge_samples.append((p, v_stored))
        elif len(corner_samples) < 40:
            corner_samples.append((p, v_stored))

    for p, ref in face_old_samples:
        old = reference(p, _old_rule)
        if ref > 1e-10:
            face_old.append(abs(old - ref) / ref)
    for p, v_stored in edge_samples:
        ref32 = reference(p, _ref_rule)
        old16 = reference(p, _old_rule)
        if ref32 > 1e-10:
            edge_err.append(abs(v_stored - ref32) / ref32)
            edge_old.append(abs(old16 - ref32) / ref32)
    for p, v_stored in corner_samples:
        ref32 = reference(p, _ref_rule)
        old16 = reference(p, _old_rule)
        if ref32 > 1e-10:
            corner_err.append(abs(v_stored - ref32) / ref32)
            corner_old.append(abs(old16 - ref32) / ref32)

    def summ(name, e, eo=None):
        if e:
            line = "  %-7s n=%4d  baseline: mean %.4f%% max %.4f%%" % (
                name, len(e), 100 * sum(e) / len(e), 100 * max(e))
            if eo:
                line += "  | old n16: mean %.4f%% max %.4f%%" % (
                    100 * sum(eo) / len(eo), 100 * max(eo))
            print(line)

    summ("face", face_err, face_old)
    summ("edge", edge_err, edge_old)
    summ("corner", corner_err, corner_old)
    alle = face_err + edge_err + corner_err
    print("  overall baseline mean %.4f%% max %.4f%% (n=%d)"
          % (100 * sum(alle) / len(alle), 100 * max(alle), len(alle)))


if __name__ == "__main__":
    main()
