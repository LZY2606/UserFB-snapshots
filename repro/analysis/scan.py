"""Cost/accuracy scan for spherical SDF quadrature parameter selection."""
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from gl import gauss_legendre
import proto3

R = 1.0

# worst-case planar distances and a sphere case, covering the whole band
PLANAR_DS = [-0.95, -0.7, -0.5, -0.3, -0.1, 0.0, 0.1, 0.3, 0.5, 0.7, 0.9, 1.2, 1.5, 1.8]
SPHERE_CASES = [(20.0, 0.5), (20.0, 0.9), (5.0, 0.0), (5.0, 0.5), (5.0, 0.9), (3.0, 0.5)]


def exact_planar(d):
    return proto3.planar_exact(d)


def exact_sphere(rs, d):
    from proto2 import sphere_exact
    return sphere_exact(d, rs)


def run(n_dir, n_rad):
    # swap radial rule into proto3
    nodes, weights = gauss_legendre(n_rad)
    proto3._rad_nodes, proto3._rad_weights = nodes, weights

    worst, mean_sum, mean_n = 0.0, 0.0, 0
    for d in PLANAR_DS:
        ref = exact_planar(d)
        v = proto3.spherical_quad(proto3.plane_sdf(d), (0, 0, 0), n_dir)
        e = abs(v - ref) / ref if ref > 1e-9 else abs(v - ref)
        worst = max(worst, e)
        if ref > 1e-6:
            mean_sum += e
            mean_n += 1
    sworst = 0.0
    for rs, d in SPHERE_CASES:
        ref = exact_sphere(rs, d)
        v = proto3.spherical_quad(proto3.sphere_sdf(rs, rs + d), (0, 0, 0), n_dir)
        sworst = max(sworst, abs(v - ref) / ref)
    mean = mean_sum / mean_n
    # rough cost: every ray does ~1 SDF eval for endpoint test + bisection (~25 evals
    # when a root exists) plus n_rad weighted evals
    return worst, mean, sworst


def main():
    print(" nDir nRad  planar max err  planar mean   sphere max err")
    for n_dir, n_rad in ((32, 4), (48, 4), (64, 4), (64, 6), (96, 6), (128, 6), (128, 8)):
        w, m, sw = run(n_dir, n_rad)
        print("%5d %4d   %.3e       %.3e     %.3e" % (n_dir, n_rad, w, m, sw))


if __name__ == "__main__":
    main()
