import numpy as np
from mahotas.features import _lbp
import mahotas.thresholding
from mahotas.features import lbp
from mahotas.features.lbp import lbp_transform, lbp_names
from mahotas.tests.utils import luispedro_jpg
import pytest

def test_shape():
    A = np.arange(32*32).reshape((32,32))
    B = np.arange(64*64).reshape((64,64))
    features0 = lbp(A, 3, 12)
    features1 = lbp(B, 3, 12)
    assert features0.shape == features1.shape

def test_nonzero():
    A = np.arange(32*32).reshape((32,32))
    features = lbp(A, 3, 12)
    features_ignore_zeros = lbp(A * (A> 256), 3, 12, ignore_zeros=True)
    assert features.sum() > 0
    assert not np.all(features == features_ignore_zeros)

def test_histogram():
    A = np.arange(32*32).reshape((32,32))
    for r in (2,3,4,5):
        assert lbp(A,r,8).sum() == A.size

def test_histogram_large():
    A = np.arange(32*32).reshape((32,32))
    for r in (2,3,4,5):
        assert lbp(A,r,12).sum() == A.size


def test_map():
    assert len(set(_lbp.map(np.arange(256,dtype=np.uint32), 8))) == 36


def test_positives():
    np.random.seed(23)
    f = np.random.random_sample((256,256))
    lbps = lbp(f, 4, 8)
    assert len(np.where(lbps == 0)[0]) < 2
    assert lbps.sum() == f.size

def test_lbp_transform():

    im = luispedro_jpg().max(2)
    transformed = lbp_transform(im, 8, 4, preserve_shape=True)
    assert transformed.shape == im.shape
    assert transformed.min() >= 0
    assert transformed.max() < 2**4
    transformed = lbp_transform(im, 8, 4, preserve_shape=False)
    assert len(transformed.shape) == 1
    assert transformed.size == im.size

    np.random.seed(234)
    im *= np.random.random(im.shape) > .1
    transformed = lbp_transform(im, 8, 4, preserve_shape=False, ignore_zeros=True)
    assert len(transformed.shape) == 1
    assert transformed.size == (im.size - (im==0).sum())


def test_count_binary1s():
    from mahotas.features.lbp import count_binary1s
    assert np.all(count_binary1s(np.zeros((23,23), np.uint8)) == np.zeros((23,23)))

    np.random.seed(3499)
    arr = np.random.randint(45,size=(23,23))
    c = count_binary1s(arr)
    assert np.all((c == 0) == (arr == 0))
    assert c.shape == arr.shape
    assert np.all(c[arr == 5] == 2)
    assert np.all(c[arr == 7] == 3)
    assert np.all(c[arr == 8] == 1)
    assert np.all(c[arr == 32] == 1)

    assert np.all(count_binary1s([128]) == [1])

def test_lbp_3d():
    im = np.arange(10*20*3).reshape((10,20,3))
    with pytest.raises(ValueError):
        lbp_transform(im, 1, 8)

def test_lbp_names():
    f = np.random.random(size=(64,72))
    f *= 255
    f = f.astype(np.uint8)

    for radius,points in [(8,6),
            (8,8),(6,6),(8,4),(12,6)]:
        assert len(lbp(f, radius, points)) == len(lbp_names(radius, points))

def test_lbp_non_contiguous():
    # https://github.com/luispedro/mahotas/issues/124
    im = luispedro_jpg(as_grey=True)[:128, :256]
    view = im[:, ::2]
    assert not view.flags.c_contiguous
    assert np.all(lbp(view, 3, 16) == lbp(np.ascontiguousarray(view), 3, 16))

def test_lbp_layouts_and_dtypes():
    # The native LBP kernel must agree with the contiguous result for every
    # supported dtype and array layout (sub-sampled views, Fortran order,
    # transposes, reversed/negative-stride views and nested lists).
    rng = np.random.default_rng(31)
    raw = rng.integers(0, 256, (24, 30)).astype(np.uint8)
    dtypes = [np.uint8, np.uint16, np.int16, np.float32, np.float64]
    for dtype in dtypes:
        src = raw.astype(dtype)
        if np.issubdtype(dtype, np.signedinteger):
            src = src - 128
        views = [
            src,
            src[::2, ::3],
            np.asfortranarray(src),
            src.T,
            src[::-1, :],
            src[:, ::-1],
            src[::-1, ::-1],
            src.tolist(),
        ]
        for radius, points in [(1, 8), (2, 16), (1.37, 12), (3, 24)]:
            for view in views:
                contiguous = np.ascontiguousarray(view, dtype=np.float64)
                ref = lbp(contiguous, radius, points)
                ref_t = lbp_transform(contiguous, radius, points)
                got = lbp(view, radius, points)
                got_t = lbp_transform(view, radius, points)
                assert np.array_equal(got, ref)
                assert np.array_equal(got_t, ref_t)
                assert got_t.dtype == np.uint32

def test_lbp_high_points_fallback():
    # Above the lookup-table threshold the direct rotation mapping is used;
    # it must still match the contiguous reference behaviour.
    rng = np.random.default_rng(5)
    im = rng.integers(0, 256, (16, 16)).astype(np.uint8)
    for points in (21, 24):
        names = lbp_names(2, points)
        hist = lbp(im, 2, points)
        assert hist.dtype == np.float64
        assert len(hist) == len(names)
        assert int(hist.sum()) == im.size

def test_lbp_ignore_zeros_layouts():
    rng = np.random.default_rng(9)
    im = rng.integers(0, 256, (20, 20)).astype(np.uint8)
    im[:6, :6] = 0
    for view in (im, np.asfortranarray(im), im[::-1, :], im[:, ::2]):
        ref = lbp(np.ascontiguousarray(view), 2, 16, ignore_zeros=True)
        got = lbp(view, 2, 16, ignore_zeros=True)
        assert np.array_equal(got, ref)
        t = lbp_transform(view, 2, 16, ignore_zeros=True, preserve_shape=False)
        assert t.ndim == 1 and t.dtype == np.uint32
