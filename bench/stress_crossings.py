"""Large-scale and stress checks for batch crossings()."""
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                '..', 'wrapper', 'python', 'PyGetIntersect'))
import PyGetIntersect as pgi  # noqa: E402
from test_crossings import reference_crossings, check_equal  # noqa: E402
from route_crossings import make_routes, make_sectors  # noqa: E402

rng = np.random.default_rng(99)

# 1. full bit-exact comparison on a bigger grid (19,200 pairs), C and F order
X = make_routes(rng, 120)
Y = make_sectors(rng, 160)
check_equal(reference_crossings(X, Y), pgi.crossings(X, Y), 'large C order')
check_equal(reference_crossings(np.asfortranarray(X), np.asfortranarray(Y)),
            pgi.crossings(np.asfortranarray(X), np.asfortranarray(Y)),
            'large F order')

# 2. production-scale timing (480k pairs, like the nightly workload)
Xb = make_routes(rng, 600)
Yb = make_sectors(rng, 800)
r = pgi.crossings(Xb, Yb)
t0 = time.process_time()
for _ in range(5):
    r = pgi.crossings(Xb, Yb)
dt = (time.process_time() - t0) / 5
pairs = 600 * 800
print('480k pairs: %.3f us/pair, %d crossings, %.2f ms/batch (CPU)'
      % (1e6 * dt / pairs, int((r['segmode'] == 0).sum()), 1e3 * dt))
assert r['dx'].shape == (600, 800) and r['segmode'].dtype == np.int32

# 3. ellipsoids interleaved in one process must not cross-contaminate
ells = [(6378137.0, 1 / 298.257223563), (6378137.0, 1 / 298.257222101),
        (6378137.0, 0.0), (6400000.0, 1 / 200.0)]
snap = {}
for rep in range(3):
    for k, (a, f) in enumerate(ells):
        r1 = pgi.crossings(X[:20], Y[:20], a, f)
        if rep == 0:
            snap[k] = {kk: vv.copy() for kk, vv in r1.items()}
        else:
            for key in r1:
                cur = r1[key].view(np.uint64) if r1[key].dtype == np.float64 \
                    else r1[key]
                ref = snap[k][key].view(np.uint64) if r1[key].dtype == np.float64 \
                    else snap[k][key]
                assert np.array_equal(cur, ref), (rep, k, key)
print('ok: repeated calls with interleaved ellipsoids are deterministic')

# 4. special geometry in Fortran order
Xs = np.asfortranarray([[60.0, 179.0, 60.0, -179.0],
                        [50.0, 10.0, 50.0, 10.0],
                        [50.0, 10.0, 51.0, 11.0]])
Ys = np.asfortranarray([[49.0, 10.5, 52.0, 10.5],
                        [85.0, 90.0, -85.0, 90.0]])
check_equal(reference_crossings(Xs, Ys), pgi.crossings(Xs, Ys),
            'special geometry F order')

# 5. output NaN pattern and types on non-intersecting pairs
r = pgi.crossings(X[:10], Y[:10])
nanmask = np.isnan(r['lat'])
assert np.array_equal(nanmask, np.isnan(r['lon']))
assert np.array_equal(nanmask.ravel(),
                      (r['segmode'] != 0).ravel())
assert set(r) == {'dx', 'dy', 'segmode', 'c', 'lat', 'lon'}
assert r['dx'].dtype == r['dy'].dtype == r['lat'].dtype == np.float64
assert r['segmode'].dtype == r['c'].dtype == np.int32
print('ok: output types, shapes and NaN placement')
