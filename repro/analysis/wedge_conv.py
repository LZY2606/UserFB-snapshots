"""Wedge (box edge) convergence: spherical quadrature self-convergence at high N."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from gl import gauss_legendre
import proto3

nodes, weights = gauss_legendre(8)
proto3._rad_nodes, proto3._rad_weights = nodes, weights

cases = [(-0.5, -0.5), (0.0, 0.0), (0.3, 0.3), (0.5, 0.2), (0.9, 0.9), (0.2, -0.4)]
for d1, d2 in cases:
    sdf = proto3.wedge_sdf(d1, d2)
    vals = {n: proto3.spherical_quad(sdf, (0, 0, 0), n) for n in (200, 400, 800, 1600)}
    ref = vals[1600]
    print("d1=%4.1f d2=%4.1f  N200=%.8f N400=%.8f N800=%.8f N1600=%.8f | err200=%.2e err400=%.2e err800=%.2e"
          % (d1, d2, vals[200], vals[400], vals[800], ref,
             abs(vals[200] - ref) / ref, abs(vals[400] - ref) / ref, abs(vals[800] - ref) / ref))
