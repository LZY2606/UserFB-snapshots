# -*- coding: utf-8 -*-
# Copyright (C) 2008-2009 Robert Webb and Luis Pedro Coelho <luis@luispedro.org>
# Copyright (C) 2011-2026 Luis Pedro Coelho <luis@luispedro.org>
#
# License: MIT (see COPYING file)

import numpy as np
from numpy.typing import ArrayLike, NDArray

from .._typing import Array
from ..histogram import fullhistogram

__all__ = [
    'lbp',
    'lbp_transform',
    ]

# Canonical (rotation-invariant) codes depend only on the number of points, so
# they are computed once and reused across calls. The workers process many
# tiles per process but, previously, each call rebuilt an O(2**points) table;
# for 24 points that table alone was hundreds of megabytes.
_canonical_cache: dict[int, NDArray[np.uint32]] = {}


def _canonical_codes(points: int) -> NDArray[np.uint32]:
    from mahotas.features import _lbp
    codes = _canonical_cache.get(points)
    if codes is None:
        codes = _lbp.canonical(points)
        _canonical_cache[points] = codes
    return codes


def lbp_transform(
    image: ArrayLike, radius: float, points: int,
    ignore_zeros: bool = False, preserve_shape: bool = True,
) -> NDArray[np.uint32]:
    '''
    transformed = lbp_transform(image, radius, points, ignore_zeros=False, preserve_shape=True)

    Compute Local Binary Pattern Transform

    The return value is an array of rotation-invariant LBP codes (one code
    per input pixel). Each pixel is compared with ``points`` neighbours on a
    circle of the given ``radius`` to obtain a ``points``-bit binary code.
    The code is then mapped to the smallest value among all its bitwise
    rotations, so that codes which differ only by a rotation are identified.
    Thus, the values are (canonical) binary codes, not consecutive indices
    (unlike the histogram positions returned by ``lbp``).

    Parameters
    ----------
    image : ndarray
        input image (2-D numpy ndarray)
    radius : number (integer or floating point)
        radius (in pixels)
    points : integer
        nr of points to consider
    ignore_zeros : boolean, optional
        whether to ignore zeros. Note that if you set this to ``True``, you
        will need to set ``preserve_shape`` to False. (default: False)
    preserve_shape : boolean, optional
        whether to return an array with the same shape as ``image``. (default:
        True)

    Returns
    -------
    transformed : ndarray of np.uint32
        Per-pixel rotation-invariant LBP codes. Shape matches ``image`` if
        ``preserve_shape`` is True (the default); otherwise it is a 1-D
        array.

    References
    ----------
    Gray Scale and Rotation Invariant Texture Classification with Local Binary Patterns
        Ojala, T. Pietikainen, M. Maenpaa, T. Lecture Notes in Computer Science (Springer)
        2000, ISSU 1842, pages 404-420
    '''
    from mahotas.features import _lbp

    if ignore_zeros and preserve_shape:
        raise ValueError('mahotas.features.lbp_transform: *ignore_zeros* and *preserve_shape* cannot both be used together')

    image = np.asanyarray(image, dtype=np.float64)
    if image.ndim != 2:
        raise ValueError('mahotas.features.lbp_transform: This function is only defined for two dimensional images')

    # The previous implementation normalised every input through
    # interpolate.shift (which copies to a C-contiguous array). The native
    # kernel reads arbitrary positive strides directly, but a reversed view
    # carries negative strides, so normalise just that case.
    if image.strides[0] < 0 or image.strides[1] < 0:
        image = np.ascontiguousarray(image)

    if ignore_zeros:
        yi, xi = np.nonzero(image)
        yi = np.ascontiguousarray(yi, dtype=np.intp)
        xi = np.ascontiguousarray(xi, dtype=np.intp)
        nout = yi.size
    else:
        yi = xi = None
        nout = image.size

    angles = np.linspace(0, 2*np.pi, points+1)[:-1]
    dys = np.ascontiguousarray(radius*np.sin(angles), dtype=np.float64)
    dxs = np.ascontiguousarray(radius*np.cos(angles), dtype=np.float64)
    codes = np.empty(nout, dtype=np.uint32)
    _lbp.transform2d(image, dys, dxs, codes, yi, xi, points)
    if preserve_shape:
        codes = codes.reshape(image.shape)
    return codes

def count_binary1s(array: ArrayLike) -> Array:
    '''
    one_count = count_binary1s(array)

    Count the number of 1s in the binary representation of integer values

    Definition::

        one_count.flat[i] == nr_of_1s_in_binary_representation_of(array.flat[i])

    Parameters
    ----------
    array : ndarray
        input array

    Returns
    -------
    one_count : ndarray
        output array of same type & shape as array
    '''
    from ..internal import _verify_is_integer_type
    array = np.array(array)
    _verify_is_integer_type(array, 'mahotas.features.lbp.count_binary1s')
    maxv = 1+int(np.log2(1+array.max()))
    counts = np.zeros_like(array)
    for _ in range(maxv):
        counts += (array & 1)
        array >>= 1
    return counts


def lbp(image: ArrayLike, radius: float, points: int, ignore_zeros: bool = False) -> NDArray[np.float64]:
    '''
    features = lbp(image, radius, points, ignore_zeros=False)

    Compute Local Binary Patterns

    The return value is a **histogram** of feature counts, where position ``i``
    corresponds to the number of pixels that had the ``i``-th possible
    rotation-invariant code (see ``lbp_transform``). As only the canonical
    codes are counted, position ``i`` does *not* correspond to the binary
    code ``i``.

    Parameters
    ----------
    image : ndarray
        input image (2-D numpy ndarray)
    radius : number (integer or floating point)
        radius (in pixels)
    points : integer
        nr of points to consider
    ignore_zeros : boolean, optional
        whether to ignore zeros (default: False)

    Returns
    -------
    features : 1-D numpy ndarray
        histogram of features. Its length is the number of rotation-invariant
        codes for ``points`` (e.g., 36 for 8 points), the same as
        ``len(lbp_names(radius, points))``. See above for a caveat on the
        interpretation of these.

    References
    ----------
    Gray Scale and Rotation Invariant Texture Classification with Local Binary Patterns
        Ojala, T. Pietikainen, M. Maenpaa, T. Lecture Notes in Computer Science (Springer)
        2000, ISSU 1842, pages 404-420
    '''
    from mahotas.features import _lbp
    codes = lbp_transform(image, radius, points, ignore_zeros=ignore_zeros, preserve_shape=False)
    if codes.size == 0:
        # fullhistogram() raises ValueError on an empty array; preserve that
        # behaviour for the all-zero + ignore_zeros=True case.
        fullhistogram(codes)
    canonical = _canonical_codes(points)
    return _lbp.histogram(codes, canonical)

def lbp_names(radius: float, points: int) -> list[str]:
    '''Return list of names (string) for LBP features

    Parameters
    ----------
    radius : number (integer or floating point)
        radius (in pixels)
    points : integer
        nr of points to consider

    Returns
    -------
    names : list of str

    See Also
    --------
    lbp : function
        Compute LBP features
    '''
    canonical = _canonical_codes(points)
    npivots = len(canonical)
    return [f'lbp_r{radius}_p{points}_{i}' for i in range(npivots)]
