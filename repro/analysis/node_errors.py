"""Node-level error analysis of the baseline volume map against exact box geometry.

Inverted box (mapInvert=true): fluid region is the box interior, solid is outside.
Exact SDF on the fluid side is positive: d = distance to the nearest box face.
"""
import glob
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid
from gl import TensorGauss3D, gauss_legendre

BOX = (0.5, 0.35, 0.25)  # UnitBox half extents 0.5 times scene scale (1, 0.7, 0.5)
CENTER = (0.0, 0.0, 0.0)  # map lives in the local mesh frame (scale only, no translation)
R = 0.1                # support radius
BALL_VOL = 4.0 / 3.0 * math.pi * R ** 3
H = 0.5 * R
K_KERNEL = 1.5 / (math.pi * H ** 3)
W0 = K_KERNEL * 2.0 / 3.0


def w_norm(r):
    q = r / H
    if q >= 2.0:
        return 0.0
    if q <= 1.0:
        return K_KERNEL * (0.5 * q ** 3 - q ** 2 + 2.0 / 3.0) / W0
    return K_KERNEL * (1.0 / 6.0 * (2.0 - q) ** 3) / W0


def local(p):
    return tuple(p[a] - CENTER[a] for a in range(3))


def box_sdf(p):
    """Exact SDF of the box mesh; inverted field sign, so fluid side (box interior) is positive."""
    q = local(p)
    inside = all(abs(q[a]) <= BOX[a] for a in range(3))
    if inside:
        return min(BOX[a] - abs(q[a]) for a in range(3))
    # outside: distance to the closest face (zero along any face plane within its slab)
    dz = [max(0.0, abs(q[a]) - BOX[a]) for a in range(3)]
    return -math.sqrt(dz[0] ** 2 + dz[1] ** 2 + dz[2] ** 2)


def feature_type(p):
    q = local(p)
    inside = all(abs(q[a]) <= BOX[a] for a in range(3))
    if not inside:
        # count how many axes break the slab
        outside_axes = sum(1 for a in range(3) if abs(q[a]) > BOX[a])
        if outside_axes >= 2:
            return "corner"
        return "edge"
    ds = sorted(BOX[a] - abs(q[a]) for a in range(3))
    if ds[1] - ds[0] < 0.05 and ds[2] - ds[0] < 0.05:
        return "corner"
    if ds[1] - ds[0] < 0.05:
        return "edge"
    return "face"


# ---------------------------------------------- 1D planar reference (normalized)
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
    """High-accuracy planar boundary volume (normalized absolute volume units)."""
    if d <= -R:
        return BALL_VOL
    if d >= R:
        return 0.0
    t_hi = min(R, d + R)

    def weighted(t):
        disk = math.pi * (R * R - (t - d) ** 2)
        return w_norm(t) * disk

    extra = _gauss_1d(weighted, 0.0, H) + _gauss_1d(weighted, H, t_hi)
    return cap_volume(d) + extra


# ---------------------------------------------- old n=16 3D scheme (exact planar SDF)
_old_rule = TensorGauss3D(16)


def old_scheme(d):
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
    return _old_rule.integrate(integrand, (-R, -R, -R), (R, R, R))


def main():
    cdm = glob.glob(os.path.join(HERE, "run_baseline", "Cache", "*.cdm"))[0]
    grid = CdmGrid(cdm)
    dist_nodes, vol_nodes = grid.nodes[0], grid.nodes[1]

    buckets = {}
    deep = []
    far = []
    sdf_mismatch = 0.0
    for l, raw_v in enumerate(vol_nodes):
        p = grid.node_position(l)
        d_exact = box_sdf(p)
        d_stored = dist_nodes[l]
        if d_stored != 1.7976931348623157e308:
            sdf_mismatch = max(sdf_mismatch, abs(d_stored - d_exact))

        if raw_v == 1.7976931348623157e308:
            continue
        feat = feature_type(p)
        if d_exact <= -R:
            deep.append((p, d_exact, raw_v, feat))
        elif d_exact >= 2.0 * R:
            far.append((p, d_exact, raw_v))
        elif -R < d_exact < 2.0 * R:
            key = round(d_exact / R, 1)
            buckets.setdefault((feat, key), []).append((d_exact, raw_v))

    print("max |stored SDF - exact box SDF| over all nodes: %.3e" % sdf_mismatch)
    print()
    print("deep solid (d <= -R): n=%d" % len(deep))
    errs = [abs(v - BALL_VOL) / BALL_VOL for _, _, v, _ in deep]
    print("  full volume target %.8f  mean rel err %.4f%%  max rel err %.4f%%"
          % (BALL_VOL, 100.0 * sum(errs) / len(errs), 100.0 * max(errs)))
    print()
    print("far region (d >= 2R): n=%d, stored values min/max = %.3e / %.3e"
          % (len(far), min(v for _, _, v in far), max(v for _, _, v in far)))
    print()
    print("near-wall band, face nodes only (planar geometry):")
    print(" d/R   n     mean stored   planar1D ref   old n16     err vs 1D    err old vs 1D")
    all_face_err, all_old_err = [], []
    for key in sorted(k for k in set(kk[1] for kk in buckets) if ("face", k) in buckets):
        rows = buckets[("face", key)]
        d = rows[0][0]
        ref = planar_ref(d)
        old = old_scheme(d)
        mean_v = sum(v for _, v in rows) / len(rows)
        e_new = abs(mean_v - ref) / ref if ref > 1e-9 else abs(mean_v - ref)
        e_old = abs(old - ref) / ref if ref > 1e-9 else abs(old - ref)
        all_face_err.append((e_new, len(rows)))
        all_old_err.append((e_old, len(rows)))
        print("%5.1f %4d  %.8f  %.8f  %.8f  %8.4f%%  %8.4f%%"
              % (key, len(rows), mean_v, ref, old, 100 * e_new, 100 * e_old))

    def weighted_mean(errs):
        tot = sum(n for _, n in errs)
        return sum(e * n for e, n in errs) / tot

    print()
    print("face nodes: weighted mean err baseline-vs-planar1D = %.4f%%, old n16-vs-planar1D = %.4f%%"
          % (100 * weighted_mean(all_face_err), 100 * weighted_mean(all_old_err)))
    edge_n = sum(len(v) for (f, _), v in buckets.items() if f == "edge")
    corner_n = sum(len(v) for (f, _), v in buckets.items() if f == "corner")
    print("non-planar nodes in band: edges=%d corners=%d (excluded from planar check)" % (edge_n, corner_n))


if __name__ == "__main__":
    main()
