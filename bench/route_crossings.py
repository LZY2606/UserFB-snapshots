"""Crossing check of planned route legs against sector boundary legs.

Builds a synthetic set of flight-plan legs and airspace sector boundary legs
over central Europe, runs PyGetIntersect.crossings on all pairs and reports
the time per pair and how many legs actually cross a boundary.

    bash wrapper/python/PyGetIntersect/build.sh
    python3 bench/route_crossings.py [n_routes] [n_boundary]
"""
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                '..', 'wrapper', 'python', 'PyGetIntersect'))
import PyGetIntersect as pgi  # noqa: E402


def legs_from_waypoints(wp):
    return np.hstack([wp[:-1], wp[1:]])


def make_routes(rng, n):
    out = []
    while sum(len(r) for r in out) < n:
        k = rng.integers(3, 9)
        start = np.array([rng.uniform(44, 56), rng.uniform(-2, 22)])
        steps = rng.normal(0, 1.2, size=(k, 2)) + rng.normal(0, 1.5, size=2)
        wp = np.vstack([start, start + np.cumsum(steps, axis=0)])
        out.append(legs_from_waypoints(wp))
    return np.vstack(out)[:n]


def make_sectors(rng, n):
    out = []
    while sum(len(r) for r in out) < n:
        c = np.array([rng.uniform(45, 55), rng.uniform(0, 20)])
        k = rng.integers(5, 12)
        ang = np.sort(rng.uniform(0, 2 * np.pi, k))
        rad = rng.uniform(0.8, 3.0, k)
        wp = c + np.c_[rad * np.sin(ang), 1.5 * rad * np.cos(ang)]
        wp = np.vstack([wp, wp[:1]])
        out.append(legs_from_waypoints(wp))
    return np.vstack(out)[:n]


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 60
    m = int(sys.argv[2]) if len(sys.argv) > 2 else 80
    rng = np.random.default_rng(20240611)
    X = make_routes(rng, n)
    Y = make_sectors(rng, m)

    t0 = time.perf_counter()
    r = pgi.crossings(X, Y)
    t = time.perf_counter() - t0

    hits = int((r['segmode'] == 0).sum())
    print('pairs: %d x %d = %d' % (n, m, n * m))
    print('time per pair: %.2f us' % (1e6 * t / (n * m)))
    print('crossing pairs: %d' % hits)
    i, j = np.argwhere(r['segmode'] == 0)[0]
    print('first crossing: leg %d x boundary %d at %.6f %.6f'
          % (i, j, r['lat'][i, j], r['lon'][i, j]))


if __name__ == '__main__':
    main()
