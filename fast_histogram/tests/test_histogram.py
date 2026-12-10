import numpy as np
import pytest
from hypothesis import HealthCheck, assume, example, given, settings
from hypothesis import strategies as st
from hypothesis.extra.numpy import arrays

from ..histogram import histogram1d, histogram2d, histogramdd

# NOTE: For now we randomly generate values ourselves when comparing to Numpy -
# ideally we would make use of hypothesis to do this but when we do this we run
# into issues with the numpy implementation too. We have a separate test to
# make sure our implementation works with arbitrary hypothesis-generated
# arrays.


@given(
    size=st.integers(0, 50),
    nx=st.integers(1, 10),
    xmin=st.floats(-1e10, 1e10),
    xmax=st.floats(-1e10, 1e10),
    weights=st.booleans(),
    dtype=st.sampled_from([">f4", "<f4", ">f8", "<f8"]),
)
@settings(max_examples=1000)
def test_1d_compare_with_numpy(size, nx, xmin, xmax, weights, dtype):
    # For now we randomly generate values ourselves - ideally we would make use
    # of hypothesis to do this but when we do this we run into issues with the
    # numpy implementation too. We have a separate test to make sure our
    # implementation works with arbitrary hypothesis-generated arrays.
    values = np.random.uniform(-1000, 1000, size * 2).astype(dtype)

    # Numpy will automatically cast the bounds to the dtype so we should do this
    # here to get consistent results
    xmin = float(np.array(xmin, dtype=dtype))
    xmax = float(np.array(xmax, dtype=dtype))

    if xmax <= xmin:
        assume(False)

    if weights:
        w = values[:size]
    else:
        w = None

    x = values[size:]

    reference = np.histogram(x, bins=nx, weights=w, range=(xmin, xmax))[0]

    # First, check the Numpy result because it sometimes doesn't make sense. See
    # bug report https://github.com/numpy/numpy/issues/9435
    # FIXME: for now use < since that's what our algorithm does
    inside = (x < xmax) & (x >= xmin)
    if weights:
        assume(np.allclose(np.sum(w[inside]), np.sum(reference)))
    else:
        n_inside = np.sum(inside)
        assume(n_inside == np.sum(reference))

    fast = histogram1d(x, bins=nx, weights=w, range=(xmin, xmax))

    # Numpy returns results for 32-bit results as a 32-bit histogram, but only
    # for 1D arrays. Since this is a summation variable it makes sense to
    # return 64-bit, so rather than changing the behavior of histogram1d, we
    # cast to 32-bit float here.
    if x.dtype.kind == "f" and x.dtype.itemsize == 4:
        rtol = 1e-7
    else:
        rtol = 1e-14

    np.testing.assert_allclose(fast, reference, rtol=rtol)

    fastdd = histogramdd((x,), bins=nx, weights=w, range=[(xmin, xmax)])
    np.testing.assert_array_equal(fast, fastdd)


@given(
    size=st.integers(0, 50),
    nx=st.integers(1, 10),
    xmin=st.floats(-1e10, 1e10),
    xmax=st.floats(-1e10, 1e10),
    ny=st.integers(1, 10),
    ymin=st.floats(-1e10, 1e10),
    ymax=st.floats(-1e10, 1e10),
    weights=st.booleans(),
    dtype=st.sampled_from([">f4", "<f4", ">f8", "<f8"]),
)
@settings(max_examples=1000)
def test_2d_compare_with_numpy(size, nx, xmin, xmax, ny, ymin, ymax, weights, dtype):
    # For now we randomly generate values ourselves - ideally we would make use
    # of hypothesis to do this but when we do this we run into issues with the
    # numpy implementation too. We have a separate test to make sure our
    # implementation works with arbitrary hypothesis-generated arrays.
    values = np.random.uniform(-1000, 1000, size * 3).astype(dtype)

    # Numpy will automatically cast the bounds to the dtype so we should do this
    # here to get consistent results
    xmin = float(np.array(xmin, dtype=dtype))
    xmax = float(np.array(xmax, dtype=dtype))
    ymin = float(np.array(ymin, dtype=dtype))
    ymax = float(np.array(ymax, dtype=dtype))

    if xmax <= xmin or ymax <= ymin:
        return

    if weights:
        w = values[:size]
    else:
        w = None

    x = values[size : size * 2]
    y = values[size * 2 :]

    reference = np.histogram2d(
        x, y, bins=(nx, ny), weights=w, range=((xmin, xmax), (ymin, ymax))
    )[0]

    # First, check the Numpy result because it sometimes doesn't make sense. See
    # bug report https://github.com/numpy/numpy/issues/9435.
    # FIXME: for now use < since that's what our algorithm does
    inside = (x < xmax) & (x >= xmin) & (y < ymax) & (y >= ymin)
    if weights:
        assume(np.allclose(np.sum(w[inside]), np.sum(reference)))
    else:
        n_inside = np.sum(inside)
        assume(n_inside == np.sum(reference))

    fast = histogram2d(
        x, y, bins=(nx, ny), weights=w, range=((xmin, xmax), (ymin, ymax))
    )

    if x.dtype.kind == "f" and x.dtype.itemsize == 4:
        rtol = 1e-7
    else:
        rtol = 1e-14

    np.testing.assert_allclose(fast, reference, rtol=rtol)

    fastdd = histogramdd(
        (x, y), bins=(nx, ny), weights=w, range=((xmin, xmax), (ymin, ymax))
    )
    np.testing.assert_array_equal(fast, fastdd)


@given(
    size=st.integers(0, 50),
    hist_size=st.integers(1, 1e5),
    bins=arrays(elements=st.integers(1, 10), shape=st.integers(1, 5), dtype=np.int32),
    ranges=arrays(
        elements=st.floats(1e-10, 1e5), dtype="<f8", shape=(10,), unique=True
    ),
    weights=st.booleans(),
    dtype=st.sampled_from([">f4", "<f4", ">f8", "<f8"]),
)
@settings(max_examples=1000)
def test_dd_compare_with_numpy(size, hist_size, bins, ranges, weights, dtype):
    ndim = len(bins)

    # For now we randomly generate values ourselves - ideally we would make use
    # of hypothesis to do this but when we do this we run into issues with the
    # numpy implementation too. We have a separate test to make sure our
    # implementation works with arbitrary hypothesis-generated arrays.
    values = np.random.uniform(-1000, 1000, size * (ndim + 1)).astype(dtype)

    ranges = ranges.astype(dtype)
    ranges = ranges[:ndim]

    # Ranges are symmetric because otherwise the probability of samples falling inside
    # is just too small and we would just be testing a bunch of empty histograms.
    ranges = np.vstack((-ranges, ranges)).T

    # Numpy will automatically cast the bounds to the dtype so we should do this
    # here to get consistent results
    ranges = ranges.astype(dtype)

    if weights:
        w = values[:size]
    else:
        w = None

    sample = tuple(values[size * (i + 1) : size * (i + 2)] for i in range(ndim))

    reference = np.histogramdd(sample, bins=bins, weights=w, range=ranges)[0]

    # First, check the Numpy result because it sometimes doesn't make sense. See
    # bug report https://github.com/numpy/numpy/issues/9435.
    # FIXME: for now use < since that's what our algorithm does
    inside = (sample[0] < ranges[0][1]) & (sample[0] >= ranges[0][0])
    if ndim > 1:
        for i in range(ndim - 1):
            inside = (
                inside
                & (sample[i + 1] < ranges[i + 1][1])
                & (sample[i + 1] >= ranges[i + 1][0])
            )
    if weights:
        assume(np.allclose(np.sum(w[inside]), np.sum(reference)))
    else:
        n_inside = np.sum(inside)
        assume(n_inside == np.sum(reference))

    fast = histogramdd(sample, bins=bins, weights=w, range=ranges)

    if sample[0].dtype.kind == "f" and sample[0].dtype.itemsize == 4:
        rtol = 1e-7
    else:
        rtol = 1e-14

    np.testing.assert_allclose(fast, reference, rtol=rtol)


def test_nd_arrays():
    x = np.random.random(1000)

    result_1d = histogram1d(x, bins=10, range=(0, 1))
    result_3d = histogram1d(x.reshape((10, 10, 10)), bins=10, range=(0, 1))
    result_3d_dd = histogramdd((x.reshape((10, 10, 10)),), bins=10, range=((0, 1),))

    np.testing.assert_equal(result_1d, result_3d)
    np.testing.assert_equal(result_1d, result_3d_dd)

    y = np.random.random(1000)

    result_1d = histogram2d(x, y, bins=(10, 10), range=[(0, 1), (0, 1)])
    result_3d = histogram2d(
        x.reshape((10, 10, 10)),
        y.reshape((10, 10, 10)),
        bins=(10, 10),
        range=[(0, 1), (0, 1)],
    )
    result_3d_dd = histogramdd(
        (x.reshape((10, 10, 10)), y.reshape((10, 10, 10))),
        bins=(10, 10),
        range=[(0, 1), (0, 1)],
    )

    np.testing.assert_equal(result_1d, result_3d)
    np.testing.assert_equal(result_1d, result_3d_dd)


def test_list():
    # Make sure that lists can be passed in

    x_list = [1.4, 2.1, 4.2]
    x_arr = np.array(x_list)

    y_list = [2.4, 1.1, 3.2]
    y_arr = np.array(y_list)

    z_list = [3.4, 3.1, 2.2]
    z_arr = np.array(z_list)

    result_list_1d = histogram1d(x_list, bins=10, range=(0, 10))
    result_arr_1d = histogram1d(x_arr, bins=10, range=(0, 10))

    np.testing.assert_equal(result_list_1d, result_arr_1d)

    result_list_2d = histogram2d(x_list, y_list, bins=10, range=[(0, 10), (0, 10)])
    result_arr_2d = histogram2d(x_arr, y_arr, bins=10, range=[(0, 10), (0, 10)])

    np.testing.assert_equal(result_list_2d, result_arr_2d)

    result_list_dd1 = histogramdd(x_list, bins=10, range=((0, 10),))
    result_arr_dd1 = histogramdd(x_arr, bins=10, range=((0, 10),))

    np.testing.assert_equal(result_list_dd1, result_arr_dd1)

    result_list_dd2 = histogramdd(
        (x_list, y_list, z_list), bins=10, range=((0, 10), (0, 10), (0, 10))
    )
    result_arr_dd2 = histogramdd(
        (x_arr, y_arr, z_arr), bins=10, range=((0, 10), (0, 10), (0, 10))
    )

    np.testing.assert_equal(result_list_dd2, result_arr_dd2)


def test_histogramdd_interface():
    # make sure the interface of histogramdd works as numpy.histogramdd
    x_list = [1.4, 2.1, 4.2, 8.7, 5.1]
    x_arr = np.array(x_list)
    y_list = [6.6, 3.2, 2.9, 3.9, 0.1]
    y_arr = np.array(y_list)

    # test 1D (needs special handling in case the sample is a list)
    sample = x_arr
    result_np, _ = np.histogramdd(sample, bins=10, range=((0, 10),))
    result_fh = histogramdd(sample, bins=10, range=((0, 10),))
    np.testing.assert_equal(result_np, result_fh)

    sample = x_list
    result_np, _ = np.histogramdd(sample, bins=10, range=((0, 10),))
    result_fh = histogramdd(sample, bins=10, range=((0, 10),))
    np.testing.assert_equal(result_np, result_fh)

    # test (D, N) array_like
    sample = (x_arr, y_arr)
    result_np, _ = np.histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    result_fh = histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    np.testing.assert_equal(result_np, result_fh)

    sample = [x_arr, y_arr]
    result_np, _ = np.histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    result_fh = histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    np.testing.assert_equal(result_np, result_fh)

    sample = (x_list, y_list)
    result_np, _ = np.histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    result_fh = histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    np.testing.assert_equal(result_np, result_fh)

    sample = [x_list, y_list]
    result_np, _ = np.histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    result_fh = histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    np.testing.assert_equal(result_np, result_fh)

    # test (N, D) array
    sample = np.vstack([x_arr, y_arr]).T
    result_np, _ = np.histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    result_fh = histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    np.testing.assert_equal(result_np, result_fh)

    sample = np.vstack([x_list, y_list]).T
    result_np, _ = np.histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    result_fh = histogramdd(sample, bins=10, range=((0, 10), (0, 10)))
    np.testing.assert_equal(result_np, result_fh)


def test_non_contiguous():
    x = np.random.random((10, 10, 10))[::2, ::3, :]
    y = np.random.random((10, 10, 10))[::2, ::3, :]
    z = np.random.random((10, 10, 10))[::2, ::3, :]
    w = np.random.random((10, 10, 10))[::2, ::3, :]

    assert not x.flags.c_contiguous
    assert not x.flags.f_contiguous

    result_1 = histogram1d(x, bins=10, range=(0, 1))
    result_2 = histogram1d(x.copy(), bins=10, range=(0, 1))

    np.testing.assert_equal(result_1, result_2)

    result_1 = histogram1d(x, bins=10, range=(0, 1), weights=w)
    result_2 = histogram1d(x.copy(), bins=10, range=(0, 1), weights=w)

    np.testing.assert_equal(result_1, result_2)

    result_1 = histogram2d(x, y, bins=(10, 10), range=[(0, 1), (0, 1)])
    result_2 = histogram2d(x.copy(), y.copy(), bins=(10, 10), range=[(0, 1), (0, 1)])

    np.testing.assert_equal(result_1, result_2)

    result_1 = histogram2d(x, y, bins=(10, 10), range=[(0, 1), (0, 1)], weights=w)
    result_2 = histogram2d(
        x.copy(), y.copy(), bins=(10, 10), range=[(0, 1), (0, 1)], weights=w
    )

    np.testing.assert_equal(result_1, result_2)

    result_1 = histogramdd((x, y, z), bins=(10, 10, 10), range=[(0, 1), (0, 1), (0, 1)])
    result_2 = histogramdd(
        (x.copy(), y.copy(), z.copy()),
        bins=(10, 10, 10),
        range=[(0, 1), (0, 1), (0, 1)],
    )

    np.testing.assert_equal(result_1, result_2)

    result_1 = histogramdd(
        (x, y, z), bins=(10, 10, 10), range=[(0, 1), (0, 1), (0, 1)], weights=w
    )
    result_2 = histogramdd(
        (x.copy(), y.copy(), z.copy()),
        bins=(10, 10, 10),
        range=[(0, 1), (0, 1), (0, 1)],
        weights=w,
    )

    np.testing.assert_equal(result_1, result_2)


def test_array_bins():
    edges = np.array([0, 1, 2, 3, 4])

    with pytest.raises(TypeError) as exc:
        histogram1d([1, 2, 3], bins=edges, range=(0, 10))
    assert exc.value.args[0] == "bins should be an integer"

    with pytest.raises(TypeError) as exc:
        histogram2d([1, 2, 3], [1, 2, 3], bins=[edges, edges], range=[(0, 10), (0, 10)])
    assert exc.value.args[0] == "bins should be an iterable of two integers"


def test_mixed_strides():
    # Make sure all functions work properly when passed arrays with mismatched
    # strides.

    x = np.random.random((30, 20, 40, 50))[:, 10, :, 20]
    y = np.random.random((30, 40, 50))[:, :, 10]
    z = np.random.random((30, 10, 5, 80, 90))[:, 5, 2, ::2, 22]

    assert x.shape == y.shape and x.shape == z.shape
    assert x.strides != y.strides and y.strides != z.strides and z.strides != x.strides

    result_1 = histogram1d(x, bins=10, range=(0, 1))
    result_2, _ = np.histogram(x, bins=10, range=(0, 1))
    np.testing.assert_equal(result_1, result_2)

    result_3 = histogram1d(x, weights=y, bins=10, range=(0, 1))
    result_4, _ = np.histogram(x, weights=y, bins=10, range=(0, 1))
    np.testing.assert_equal(result_3, result_4)

    result_5 = histogram2d(x, y, bins=(10, 10), range=[(0, 1), (0, 1)])
    result_6, _, _ = np.histogram2d(
        x.ravel(), y.ravel(), bins=(10, 10), range=[(0, 1), (0, 1)]
    )
    np.testing.assert_equal(result_5, result_6)

    result_7 = histogram2d(x, y, weights=z, bins=(10, 10), range=[(0, 1), (0, 1)])
    result_8, _, _ = np.histogram2d(
        x.ravel(), y.ravel(), weights=z.ravel(), bins=(10, 10), range=[(0, 1), (0, 1)]
    )
    np.testing.assert_equal(result_7, result_8)

    result_9 = histogramdd((x, y), bins=(10, 10), range=[(0, 1), (0, 1)])
    result_10, _, _ = np.histogram2d(
        x.ravel(), y.ravel(), bins=(10, 10), range=[(0, 1), (0, 1)]
    )
    np.testing.assert_equal(result_9, result_10)

    result_11 = histogramdd((x, y), weights=z, bins=(10, 10), range=[(0, 1), (0, 1)])
    result_12, _, _ = np.histogram2d(
        x.ravel(), y.ravel(), weights=z.ravel(), bins=(10, 10), range=[(0, 1), (0, 1)]
    )
    np.testing.assert_equal(result_11, result_12)


def test_scalar_arrays():
    # Regression test for a bug that caused a segmentation fault to occur
    # when passing in 0-d scalar arrays.

    x0 = np.array(1.5)
    y0 = np.array(2.5)
    z0 = np.array(3.5)

    x1 = np.array([1.5])
    y1 = np.array([2.5])
    z1 = np.array([3.5])

    for weights in (False, True):
        if weights:
            w0 = np.array(1.0)
            w1 = np.array([1.0])
        else:
            w0 = None
            w1 = None

        expected_1d = histogram1d(x1, weights=w0, bins=10, range=(0, 10))
        expected_2d = histogram2d(x1, y1, weights=w0, bins=10, range=[(0, 10), (0, 10)])
        expected_dd = histogramdd(
            (x1, y1, z1), weights=w0, bins=10, range=[(0, 10), (0, 10), (0, 10)]
        )

        actual_1d = histogram1d(x0, weights=w1, bins=10, range=(0, 10))
        actual_2d = histogram2d(x0, y0, weights=w1, bins=10, range=[(0, 10), (0, 10)])
        actual_dd = histogramdd(
            (x0, y0, z0), weights=w1, bins=10, range=[(0, 10), (0, 10), (0, 10)]
        )

        np.testing.assert_equal(actual_1d, expected_1d)
        np.testing.assert_equal(actual_2d, expected_2d)
        np.testing.assert_equal(actual_dd, expected_dd)


def test_invalid_list():
    # Make sure that we don't segfault is lists that don't convert to numerical
    # arrays are used.

    x_list = [1.4, 2.1, 3.2]
    y_list = [2.4, 1.1, 3.3]
    z_list = [3.4, 3.1, 2.2]
    invalid_list = [2.3, 1.2, "a"]

    with pytest.raises(TypeError, match="x is not or cannot be converted"):
        histogram1d(invalid_list, bins=10, range=(0, 10))

    with pytest.raises(TypeError, match="weights is not or cannot be converted"):
        histogram1d(x_list, weights=invalid_list, bins=10, range=(0, 10))

    with pytest.raises(TypeError, match="x is not or cannot be converted"):
        histogram2d(invalid_list, y_list, bins=10, range=[(0, 10), (0, 10)])

    with pytest.raises(TypeError, match="y is not or cannot be converted"):
        histogram2d(x_list, invalid_list, bins=10, range=[(0, 10), (0, 10)])

    with pytest.raises(TypeError, match="weights is not or cannot be converted"):
        histogram2d(
            x_list, y_list, weights=invalid_list, bins=10, range=[(0, 10), (0, 10)]
        )

    with pytest.raises(TypeError, match="input is not or cannot be converted"):
        histogramdd(invalid_list, bins=10, range=((0, 10),))

    with pytest.raises(TypeError, match="input is not or cannot be converted"):
        histogramdd(
            (invalid_list, y_list, z_list), bins=10, range=((0, 10), (0, 10), (0, 10))
        )

    with pytest.raises(TypeError, match="input is not or cannot be converted"):
        histogramdd(
            (x_list, invalid_list, z_list), bins=10, range=((0, 10), (0, 10), (0, 10))
        )

    with pytest.raises(TypeError, match="input is not or cannot be converted"):
        histogramdd(
            (x_list, y_list, invalid_list), bins=10, range=((0, 10), (0, 10), (0, 10))
        )

    with pytest.raises(TypeError, match="weights is not or cannot be converted"):
        histogramdd(
            (x_list, y_list, z_list),
            weights=invalid_list,
            bins=10,
            range=((0, 10), (0, 10), (0, 10)),
        )


@pytest.mark.parametrize("use_weights", [False, True])
def test_histogramdd_mismatched_lengths(use_weights):
    # Regression test for a bug where the dimension-mismatch error cleanup
    # loop used the wrong variable (arrays[i] instead of arrays[j]), causing
    # a use-after-free on one array and leaking all others.
    a = np.array([1.0, 2.0])
    b = np.array([1.0, 2.0, 3.0])
    w = np.array([1.0, 2.0]) if use_weights else None
    with pytest.raises(RuntimeError, match="Lengths"):
        histogramdd((a, b), bins=10, range=[(0, 10), (0, 10)], weights=w)


@pytest.mark.parametrize("dtype", ["<f4", ">f4", "<f8", ">f8"])
@pytest.mark.parametrize("use_weights", [False, True])
def test_histogramdd_nan_and_inf_excluded(dtype, use_weights):
    # Any sample that is NaN or +/-inf in any dimension must never be
    # counted, matching histogram1d/histogram2d exactly.
    rng = np.random.default_rng(123)
    x = rng.normal(size=300).astype(dtype)
    y = rng.normal(size=300).astype(dtype)
    x[::37] = np.nan
    y[::41] = np.nan
    x[::53] = np.inf
    y[::59] = -np.inf
    r = [(-3.0, 3.0), (-3.0, 3.0)]
    w = rng.normal(size=300) if use_weights else None

    dd = histogramdd((x, y), bins=(12, 12), range=r, weights=w)
    d2 = histogram2d(x, y, bins=(12, 12), range=r, weights=w)
    # The reported discrepancy: dd and 2d used to disagree on NaN events.
    np.testing.assert_array_equal(dd, d2)

    finite = np.isfinite(x) & np.isfinite(y)
    inside = finite & (x >= -3.0) & (x < 3.0) & (y >= -3.0) & (y < 3.0)
    if use_weights:
        assert np.isclose(dd.sum(), w[inside].sum())
    else:
        assert dd.sum() == inside.sum()


def test_histogramdd_nan_three_dimensions():
    # A NaN in any one dimension must exclude the whole sample in 3-D.
    rng = np.random.default_rng(9)
    ev = rng.normal(size=(200, 3)).astype(np.float32)
    ev[5, 2] = np.nan
    ev[6, 0] = np.inf
    ev[7, 1] = -np.inf
    r3 = [(-3.0, 3.0), (-3.0, 3.0), (-3.0, 3.0)]
    h = histogramdd(ev, bins=(8, 8, 8), range=r3)
    inside = np.isfinite(ev).all(axis=1)
    for j in range(3):
        inside &= (ev[:, j] >= -3.0) & (ev[:, j] < 3.0)
    assert h.sum() == inside.sum()
    assert h.dtype == np.float64 and h.shape == (8, 8, 8)


@pytest.mark.parametrize("dtype", ["<f4", "<f8", ">f4", ">f8", np.int32, np.int64])
def test_histogramdd_input_forms_equivalent(dtype):
    rng = np.random.default_rng(7)
    if np.dtype(dtype).kind == "f":
        a = rng.normal(size=(250, 3)).astype(dtype)
    else:
        a = rng.integers(-3, 4, size=(250, 3)).astype(dtype)
    bins = (7, 7, 5)
    r3 = [(-4.0, 4.0), (-4.0, 4.0), (-4.0, 4.0)]

    tuple_form = histogramdd((a[:, 0], a[:, 1], a[:, 2]), bins, r3)
    array_form = histogramdd(a, bins, r3)
    f_form = histogramdd(np.asfortranarray(a), bins, r3)
    list_form = histogramdd([a[:, 0], a[:, 1], a[:, 2]], bins, r3)

    np.testing.assert_array_equal(array_form, tuple_form)
    np.testing.assert_array_equal(f_form, tuple_form)
    np.testing.assert_array_equal(list_form, tuple_form)
    # strided / reversed views of the same data count identically
    rev = a[::-1]
    np.testing.assert_array_equal(
        histogramdd(rev, bins, r3),
        histogramdd((rev[:, 0].copy(), rev[:, 1].copy(), rev[:, 2].copy()),
                    bins, r3),
    )
    stepped = a[::2]
    np.testing.assert_array_equal(
        histogramdd(stepped, bins, r3),
        histogramdd((stepped[:, 0].copy(), stepped[:, 1].copy(),
                     stepped[:, 2].copy()), bins, r3),
    )


def test_histogramdd_boundary_placement():
    # Lower bound is included, upper bound excluded, a value immediately
    # below the upper edge lands in the final bin.
    xmin, xmax, nx = -4.0, 4.0, 8
    x = np.array([xmin, np.nextafter(xmin, np.inf), 0.0,
                  np.nextafter(xmax, -np.inf), xmax,
                  np.nextafter(xmax, np.inf)], dtype=np.float64)
    h = histogramdd((x,), bins=nx, range=[(xmin, xmax)])
    assert h[0] == 2          # exact lower edge and the next value up
    assert h[-1] == 1         # value hugging the upper edge
    assert h.sum() == 4       # the two values >= xmax are excluded
    # identical arithmetic through the (N, 1) array interface
    np.testing.assert_array_equal(h, histogramdd(x.reshape(-1, 1), nx,
                                                 [(xmin, xmax)]))


def test_histogramdd_zero_d_and_empty():
    # 0-D scalar arrays behave like a single-element 1-D array.
    h = histogramdd(np.array(0.5), bins=10, range=[(0.0, 1.0)])
    np.testing.assert_array_equal(
        h, histogram1d(np.array([0.5]), bins=10, range=(0.0, 1.0))
    )
    h0 = histogramdd(np.zeros((0, 3), np.float32), bins=(4, 4, 4),
                     range=[(-1.0, 1.0)] * 3)
    assert h0.shape == (4, 4, 4) and h0.dtype == np.float64
    assert np.count_nonzero(h0) == 0
