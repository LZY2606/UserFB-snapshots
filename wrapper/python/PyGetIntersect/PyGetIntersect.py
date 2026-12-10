import ctypes
import os

import numpy as np

_here = os.path.dirname(os.path.abspath(__file__))
intersect_dso = ctypes.CDLL(os.path.join(_here, 'intersect_dso.so'))

WGS84_A = 6378137.0
WGS84_F = 1 / 298.257223563

intersect_c = intersect_dso.intersect
intersect_c.argtypes = ([ctypes.c_double] * 6) + ([ctypes.POINTER(ctypes.c_double)] * 2)

segment_c = intersect_dso.segment
segment_c.argtypes = (([ctypes.c_double] * 10)
                      + ([ctypes.POINTER(ctypes.c_double)] * 2)
                      + ([ctypes.POINTER(ctypes.c_int)] * 2))

position_c = intersect_dso.position
position_c.argtypes = ([ctypes.c_double] * 7) + ([ctypes.POINTER(ctypes.c_double)] * 2)

crossings_batch_c = intersect_dso.crossings_batch
crossings_batch_c.argtypes = (
    [ctypes.c_double, ctypes.c_double,
     ctypes.POINTER(ctypes.c_double), ctypes.c_size_t,
     ctypes.c_ssize_t, ctypes.c_ssize_t,
     ctypes.POINTER(ctypes.c_double), ctypes.c_size_t,
     ctypes.c_ssize_t, ctypes.c_ssize_t]
    + [ctypes.POINTER(ctypes.c_double)] * 2
    + [ctypes.POINTER(ctypes.c_int)] * 2
    + [ctypes.POINTER(ctypes.c_double)] * 2
)


def intersect(lat1, lon1, az1, lat2, lon2, az2):
    dX = ctypes.c_double()
    dY = ctypes.c_double()

    intersect_c(
        lat1, lon1, az1, lat2, lon2, az2,
        ctypes.byref(dX), ctypes.byref(dY),
    )

    return dX.value, dY.value


def segment(latX1, lonX1, latX2, lonX2, latY1, lonY1, latY2, lonY2,
            a=WGS84_A, f=WGS84_F):
    """Intersection of segment X1-X2 with segment Y1-Y2.

    Returns (dX, dY, segmode, c): displacements along X and Y from X1 and Y1,
    segmode = kX + 3*kY (0 means the intersection lies on both segments) and
    the coincidence indicator c.
    """
    dX = ctypes.c_double()
    dY = ctypes.c_double()
    segmode = ctypes.c_int()
    c = ctypes.c_int()

    segment_c(
        a, f, latX1, lonX1, latX2, lonX2, latY1, lonY1, latY2, lonY2,
        ctypes.byref(dX), ctypes.byref(dY),
        ctypes.byref(segmode), ctypes.byref(c),
    )

    return dX.value, dY.value, segmode.value, c.value


def position(lat1, lon1, lat2, lon2, s, a=WGS84_A, f=WGS84_F):
    """Point at distance s from (lat1, lon1) along the geodesic to (lat2, lon2)."""
    lat = ctypes.c_double()
    lon = ctypes.c_double()

    position_c(a, f, lat1, lon1, lat2, lon2, s,
               ctypes.byref(lat), ctypes.byref(lon))

    return lat.value, lon.value


def crossings(routes_x, routes_y, a=WGS84_A, f=WGS84_F):
    """All-pairs intersection of two sets of route legs.

    routes_x, routes_y: array-likes of shape (n, 4) and (m, 4), each row
    (lat1, lon1, lat2, lon2) in degrees.

    Returns a dict of (n, m) arrays: dx, dy (metres along each leg from its
    first point), segmode, c, and lat, lon of the crossing point for the pairs
    whose legs actually cross (segmode == 0); NaN elsewhere.
    """
    X = np.asarray(routes_x, dtype=float)
    Y = np.asarray(routes_y, dtype=float)
    if X.ndim != 2 or X.shape[1] != 4 or Y.ndim != 2 or Y.shape[1] != 4:
        raise ValueError('routes must have shape (n, 4)')
    n, m = X.shape[0], Y.shape[0]

    dx = np.empty((n, m))
    dy = np.empty((n, m))
    mode = np.empty((n, m), dtype=np.int32)
    coinc = np.empty((n, m), dtype=np.int32)
    lat = np.full((n, m), np.nan)
    lon = np.full((n, m), np.nan)

    if n > 0 and m > 0:
        # Strides in doubles; Fortran-order and strided arrays are passed
        # through without copying.
        rstride_x, cstride_x = (s // X.itemsize for s in X.strides)
        rstride_y, cstride_y = (s // Y.itemsize for s in Y.strides)
        crossings_batch_c(
            a, f,
            X.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
            n, rstride_x, cstride_x,
            Y.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
            m, rstride_y, cstride_y,
            dx.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
            dy.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
            mode.ctypes.data_as(ctypes.POINTER(ctypes.c_int)),
            coinc.ctypes.data_as(ctypes.POINTER(ctypes.c_int)),
            lat.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
            lon.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
        )

    return {'dx': dx, 'dy': dy, 'segmode': mode, 'c': coinc,
            'lat': lat, 'lon': lon}
