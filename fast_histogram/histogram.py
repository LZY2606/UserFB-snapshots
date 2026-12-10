import numbers

import numpy as np

from ._histogram_core import (
    _histogram1d,
    _histogram1d_weighted,
    _histogram2d,
    _histogram2d_weighted,
    _histogramdd,
    _histogramdd_weighted,
)

NUMERICAL_TYPES = {"f", "i", "u"}

__all__ = ["histogram1d", "histogram2d", "histogramdd"]


def histogram1d(x, bins, range, weights=None):
    """
    Compute a 1D histogram assuming equally spaced bins.

    Parameters
    ----------
    x : `~numpy.ndarray`
        The position of the points to bin in the 1D histogram
    bins : int
        The number of bins
    range : iterable
        The range as a tuple of (xmin, xmax)
    weights : `~numpy.ndarray`
        The weights of the points in the 1D histogram

    Returns
    -------
    array : `~numpy.ndarray`
        The 1D histogram array
    """

    nx = bins

    if not np.isscalar(bins):
        raise TypeError("bins should be an integer")

    xmin, xmax = range

    if not np.isfinite(xmin):
        raise ValueError("xmin should be finite")

    if not np.isfinite(xmax):
        raise ValueError("xmax should be finite")

    if xmax <= xmin:
        raise ValueError("xmax should be greater than xmin")

    if nx <= 0:
        raise ValueError("nx should be strictly positive")

    x = np.atleast_1d(x)

    if x.dtype.kind not in NUMERICAL_TYPES:
        raise TypeError("x is not or cannot be converted to a numerical array")

    if weights is None:
        return _histogram1d(x, nx, xmin, xmax)
    else:
        weights = np.atleast_1d(weights)
        if weights.dtype.kind not in NUMERICAL_TYPES:
            raise TypeError(
                "weights is not or cannot be converted to a numerical array"
            )
        return _histogram1d_weighted(x, weights, nx, xmin, xmax)


def histogram2d(x, y, bins, range, weights=None):
    """
    Compute a 2D histogram assuming equally spaced bins.

    Parameters
    ----------
    x, y : `~numpy.ndarray`
        The position of the points to bin in the 2D histogram
    bins : int or iterable
        The number of bins in each dimension. If given as an integer, the same
        number of bins is used for each dimension.
    range : iterable
        The range to use in each dimention, as an iterable of value pairs, i.e.
        [(xmin, xmax), (ymin, ymax)]
    weights : `~numpy.ndarray`
        The weights of the points in the 1D histogram

    Returns
    -------
    array : `~numpy.ndarray`
        The 2D histogram array
    """

    if isinstance(bins, numbers.Integral):
        nx = ny = bins
    else:
        nx, ny = bins

    if not np.isscalar(nx) or not np.isscalar(ny):
        raise TypeError("bins should be an iterable of two integers")

    (xmin, xmax), (ymin, ymax) = range

    if not np.isfinite(xmin):
        raise ValueError("xmin should be finite")

    if not np.isfinite(xmax):
        raise ValueError("xmax should be finite")

    if not np.isfinite(ymin):
        raise ValueError("ymin should be finite")

    if not np.isfinite(ymax):
        raise ValueError("ymax should be finite")

    if xmax <= xmin:
        raise ValueError("xmax should be greater than xmin")

    if ymax <= ymin:
        raise ValueError("xmax should be greater than xmin")

    if nx <= 0:
        raise ValueError("nx should be strictly positive")

    if ny <= 0:
        raise ValueError("ny should be strictly positive")

    x = np.atleast_1d(x)
    y = np.atleast_1d(y)

    if x.dtype.kind not in NUMERICAL_TYPES:
        raise TypeError("x is not or cannot be converted to a numerical array")

    if y.dtype.kind not in NUMERICAL_TYPES:
        raise TypeError("y is not or cannot be converted to a numerical array")

    if weights is None:
        return _histogram2d(x, y, nx, xmin, xmax, ny, ymin, ymax)
    else:
        weights = np.atleast_1d(weights)
        if weights.dtype.kind not in NUMERICAL_TYPES:
            raise TypeError(
                "weights is not or cannot be converted to a numerical array"
            )
        return _histogram2d_weighted(x, y, weights, nx, xmin, xmax, ny, ymin, ymax)


def histogramdd(sample, bins, range, weights=None):
    """
    Compute a histogram of N samples in D dimensions.

    Parameters
    ----------
    sample : (N, D) `~numpy.ndarray`, or (D, N) array_like
        The data to be histogrammed.
        * When an array_like, each element is the list of values for single
          coordinate - such as ``histogramdd((X, Y, Z), bins, range)``.
        * When a `~numpy.ndarray`, each row is a coordinate in a D-dimensional space -
          such as ``histogramdd(np.array([p1, p2, p3]), bins, range)``.
        * In the special case of D = 1, it is allowed to pass an array or array_like
          with length N.
        The second form is converted internally into the first form, thus the first form
        is preferred.
    bins : int or iterable
        The number of bins in each dimension. If given as an integer, the same
        number of bins is used for every dimension.
    range : iterable
        The range to use in each dimention, as an iterable of D value pairs, i.e.
        [(xmin, xmax), (ymin, ymax)]
    weights : `~numpy.ndarray`
        The weights of the points in `sample`.

    Returns
    -------
    array : `~numpy.ndarray`
        The ND histogram array
    """

    if isinstance(sample, np.ndarray):
        # The C extension accepts the (N, D) array directly and describes
        # its columns via pointer/stride/type triples; avoid the per-call
        # transpose and tuple of atleast_2d views used previously.
        _sample = sample
        if _sample.dtype.kind not in NUMERICAL_TYPES:
            raise TypeError(
                "input is not or cannot be converted to a numerical array"
            )
    elif type(sample) is tuple and len(sample) > 0:
        # Hottest path: a tuple of existing, at-least-1-D ndarrays needs no
        # copies or atleast_1d calls; the C extension borrows them directly.
        all_arrays = True
        for x in sample:
            if not isinstance(x, np.ndarray) or x.ndim == 0:
                all_arrays = False
                break
        if all_arrays:
            _sample = sample
            for x in _sample:
                if x.dtype.kind not in NUMERICAL_TYPES:
                    raise TypeError(
                        "input is not or cannot be converted to a numerical array"
                    )
        else:
            _sample = None
    else:
        _sample = None

    if _sample is None:
        # Lists, tuples containing 0-D arrays or array_like items, and the
        # 1-D real-scalar case get normalized exactly as before.
        if isinstance(sample[0], numbers.Real):
            _sample = (np.atleast_1d(sample),)
        else:
            need_convert = any(
                not isinstance(x, np.ndarray) or x.ndim == 0 for x in sample
            )
            if need_convert:
                _sample = tuple(np.atleast_1d(x) for x in sample)
            else:
                _sample = tuple(sample)
        for x in _sample:
            if x.dtype.kind not in NUMERICAL_TYPES:
                raise TypeError(
                    "input is not or cannot be converted to a numerical array"
                )

    if type(bins) is int:
        _bins = bins
    elif isinstance(bins, numbers.Integral):
        # numpy integer scalars and other Integral implementations
        _bins = bins
    else:
        # The C extension accepts 1-D integer arrays and plain sequences
        # directly and performs the same length/positivity validation.
        _bins = bins
        if isinstance(_bins, np.ndarray):
            # Mirror the previous np.array(bins, dtype=np.intp): integer
            # arrays pass through, but float arrays are truncated rather
            # than rejected by the C layer's safe-cast rule.
            if not np.can_cast(_bins.dtype, np.intp, casting="safe"):
                _bins = np.asarray(_bins, dtype=np.intp)
        elif not isinstance(_bins, (tuple, list)):
            _bins = np.asarray(_bins, dtype=np.intp)

    # The C extension accepts arrays and plain nested sequences directly
    # and performs the same shape/monotonicity validation.
    if isinstance(range, (np.ndarray, tuple, list)):
        _range = range
    else:
        _range = np.asarray(range, dtype=np.double)

    if weights is None:
        return _histogramdd(_sample, _bins, _range)
    else:
        weights = np.atleast_1d(weights)
        if weights.dtype.kind not in NUMERICAL_TYPES:
            raise TypeError(
                "weights is not or cannot be converted to a numerical array"
            )
        return _histogramdd_weighted(_sample, _bins, _range, weights)
