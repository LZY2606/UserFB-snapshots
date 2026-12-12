"""Per-distance error detail to locate the worst cases."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from gl import gauss_legendre
import proto3

nodes, weights = gauss_legendre(6)
proto3._rad_nodes, proto3._rad_weights = nodes, weights

for n_dir in (64, 128, 256):
    print("=== n_dir = %d, n_rad = 6 ===" % n_dir)
    for d in (-0.95, -0.5, 0.0, 0.5, 0.9, 1.2, 1.5, 1.8):
        ref = proto3.planar_exact(d)
        v = proto3.spherical_quad(proto3.plane_sdf(d), (0, 0, 0), n_dir)
        rel = abs(v - ref) / ref if ref > 1e-12 else abs(v - ref)
        print("  d=%5.2f ref=%.8f quad=%.8f rel=%.3e" % (d, ref, v, rel))
