"""Bit-exactness and behavior checks for the batch crossings() implementation.

The reference is the old per-pair loop built only from the unchanged
single-point segment()/position() entry points.
"""
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                '..', 'wrapper', 'python', 'PyGetIntersect'))
import PyGetIntersect as pgi  # noqa: E402


def reference_crossings(routes_x, routes_y, a=pgi.WGS84_A, f=pgi.WGS84_F):
    X = np.asarray(routes_x, dtype=float)
    Y = np.asarray(routes_y, dtype=float)
    n, m = X.shape[0], Y.shape[0]
    dx = np.empty((n, m))
    dy = np.empty((n, m))
    mode = np.empty((n, m), dtype=np.int32)
    coinc = np.empty((n, m), dtype=np.int32)
    lat = np.full((n, m), np.nan)
    lon = np.full((n, m), np.nan)
    for i in range(n):
        latX1, lonX1, latX2, lonX2 = X[i]
        for j in range(m):
            latY1, lonY1, latY2, lonY2 = Y[j]
            sx, sy, k, c = pgi.segment(latX1, lonX1, latX2, lonX2,
                                       latY1, lonY1, latY2, lonY2, a, f)
            dx[i, j] = sx
            dy[i, j] = sy
            mode[i, j] = k
            coinc[i, j] = c
            if k == 0:
                lat[i, j], lon[i, j] = pgi.position(
                    latX1, lonX1, latX2, lonX2, sx, a, f)
    return {'dx': dx, 'dy': dy, 'segmode': mode, 'c': coinc,
            'lat': lat, 'lon': lon}


def bits(a):
    return a.view(np.uint64).ravel()


def check_equal(r1, r2, label):
    assert set(r1) == set(r2), label
    for k in r1:
        a, b = r1[k], r2[k]
        assert a.shape == b.shape and a.dtype == b.dtype, (label, k, a.dtype, b.dtype)
        if np.issubdtype(a.dtype, np.floating):
            nan1 = np.isnan(a).ravel()
            nan2 = np.isnan(b).ravel()
            assert np.array_equal(nan1, nan2), (label, k, 'nan pattern')
            ok = bits(a[~np.isnan(a)]) == bits(b[~np.isnan(b)])
            assert ok.all(), (label, k, 'value mismatch',
                              a[~np.isnan(a)][~ok][:3], b[~np.isnan(b)][~ok][:3])
        else:
            assert np.array_equal(a, b), (label, k)
    print('ok: %s' % label)


rng = np.random.default_rng(7)


def rand_legs(n, lat0=45.0, lon0=10.0, scale=2.0):
    p = np.column_stack([rng.normal(lat0, scale, n), rng.normal(lon0, scale, n),
                         rng.normal(lat0, scale, n), rng.normal(lon0, scale, n)])
    return p


# 1. ordinary random sets, several ellipsoids
ellipsoids = [
    (6378137.0, 1 / 298.257223563, 'WGS84'),
    (6378137.0, 1 / 298.257222101, 'GRS80'),
    (6378137.0, 0.0, 'sphere'),
    (6400000.0, 1 / 200.0, 'custom f=1/200'),
    (6378137.0, -1 / 100.0, 'custom f=-1/100'),
    (6378137.0, 1 / 50.0, 'custom f=1/50'),
]
for a, f, name in ellipsoids:
    X = rand_legs(25)
    Y = rand_legs(30)
    check_equal(reference_crossings(X, Y, a, f),
                pgi.crossings(X, Y, a, f), 'ellipsoid %s' % name)

# 2. antimeridian crossing, high latitude
special = [
    np.array([[60.0, 179.0, 60.0, -179.0], [0.0, -179.5, 0.0, 179.5]]),
    np.array([[85.0, 10.0, 85.0, 170.0], [-85.0, -170.0, -85.0, -10.0]]),
    np.array([[50.0, 10.0, 50.0, 10.0], [10.0, 10.0, 11.0, 11.0]]),  # degenerate
    np.array([[50.0, 10.0, 51.0, 11.0], [50.0, 10.0, 51.0, 11.0]]),  # coincident
    np.array([[51.0, 11.0, 50.0, 10.0], [50.0, 10.0, 51.0, 11.0]]),  # reverse coinc.
]
Ysp = [
    np.array([[49.0, 10.5, 52.0, 10.5], [85.0, 90.0, -85.0, 90.0]]),
    np.array([[60.0, 179.5, 60.0, -179.5], [0.0, 0.0, 0.0, 0.0]]),
]
for i, Xs in enumerate(special):
    for j, Ys in enumerate(Ysp):
        check_equal(reference_crossings(Xs, Ys), pgi.crossings(Xs, Ys),
                    'special geometry %d/%d' % (i, j))

# 3. dtypes, layouts, strides
X = rand_legs(20)
Y = rand_legs(24)
variants = [
    ('float32', X.astype(np.float32), Y.astype(np.float32)),
    ('int64', X.astype(np.int64), Y.astype(np.int64)),
    ('int32', X.astype(np.int32), Y.astype(np.int32)),
    ('F order', np.asfortranarray(X), np.asfortranarray(Y)),
    ('row-strided', X[::2], Y[::2]),
    ('col-strided 8-col',
     np.asfortranarray(np.tile(X, 2))[:, ::2],
     np.asfortranarray(np.tile(Y, 2))[:, ::2]),
    ('non-contig slices', X[1:15:3], Y[2:20:4]),
    ('list', X.tolist(), Y.tolist()),
    ('mixed list/f32', X.tolist(), Y.astype(np.float32)),
]
for label, Xv, Yv in variants:
    check_equal(reference_crossings(Xv, Yv), pgi.crossings(Xv, Yv),
                'input variant %s' % label)

# 4. empty inputs
for nx, ny in [(0, 5), (5, 0), (0, 0)]:
    r = pgi.crossings(np.empty((nx, 4)), np.empty((ny, 4)))
    rr = reference_crossings(np.empty((nx, 4)), np.empty((ny, 4)))
    check_equal(rr, r, 'empty %dx%d' % (nx, ny))

# 5. shape errors identical
bad = [
    (np.zeros((3,)), np.zeros((2, 4))),
    (np.zeros((3, 5)), np.zeros((2, 4))),
    (np.zeros((3, 4)), np.zeros((2, 3))),
    (np.zeros((3, 4, 1)), np.zeros((2, 4))),
]
for Xb, Yb in bad:
    try:
        pgi.crossings(Xb, Yb)
    except ValueError as e:
        assert str(e) == 'routes must have shape (n, 4)', str(e)
    else:
        raise AssertionError('expected ValueError for %s' % (Xb.shape,))
print('ok: shape errors')

# 6. single-point entry points still behave (values come from the unchanged
# library code path; the README's printed values predate this library version)
dx, dy = pgi.intersect(52.51052876689272, 13.427111890069114, 90,
                       50.05006131270985, 19.939164396314474, 0)
assert (dx, dy) == (443330.7057537484, 253739.97513117292)
assert all(isinstance(v, float) for v in (dx, dy))
la, lo = pgi.position(0.0, 0.0, 0.0, 1.0, 100000.0)
assert isinstance(la, float) and isinstance(lo, float)
assert (la, lo) == (0.0, 0.8983152841195217)
sx, sy, k, c = pgi.segment(0, 0, 0, 1, 0, 0.5, 1, 0.5)
assert (type(sx), type(sy), type(k), type(c)) == (float, float, int, int)
assert (k, c) == (0, 0)
print('ok: single-point entry points')

# 7. timing: CPU time, old vs new on the bench workload
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__))))
from route_crossings import make_routes, make_sectors  # noqa: E402

rng2 = np.random.default_rng(20240611)
Xb = make_routes(rng2, 60)
Yb = make_sectors(rng2, 80)


def cpu_time(fn, reps):
    fn()  # warmup
    t0 = time.process_time()
    for _ in range(reps):
        fn()
    return (time.process_time() - t0) / reps


t_new = cpu_time(lambda: pgi.crossings(Xb, Yb), 50)
t_old = cpu_time(lambda: reference_crossings(Xb, Yb), 3)
pairs = 60 * 80
print('old: %.3f us/pair  new: %.3f us/pair  speedup %.2fx (target >= 6.5x)'
      % (1e6 * t_old / pairs, 1e6 * t_new / pairs, t_old / t_new))
