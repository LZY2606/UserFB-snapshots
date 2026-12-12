// Part of mahotas. See LICENSE file for License
// Copyright 2008-2013 Luis Pedro Coelho <luis@luispedro.org>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <vector>

#include "../utils.hpp"
#include "../numpypp/numpy.hpp"

namespace{

const char TypeErrorMsg[] =
    "Type not understood. "
    "This is caused by either a direct call to _lbp (which is dangerous: types are not checked!) or a bug in mahotas.\n";


inline
npy_uint32 roll_right(npy_uint32 v, int points) {
    return (v >> 1) | ((v & 1) << (points-1));
}

inline
npy_uint32 map(npy_uint32 v, int points) {
    npy_uint32 min = v;
    for (int i = 0; i != points; ++i) {
        v = roll_right(v, points);
        if (v < min) min = v;
    }
    return min;
}

PyObject* py_map(PyObject* self, PyObject* args) {
    PyArrayObject* array;
    int npoints;
    if (!PyArg_ParseTuple(args,"Oi", &array, &npoints) ||
        !PyArray_Check(array) || PyArray_TYPE(array) != NPY_UINT32  ||
        PyArray_NDIM(array) != 1 || !PyArray_ISCONTIGUOUS(array) ) {
            PyErr_SetString(PyExc_RuntimeError,TypeErrorMsg);
            return NULL;
    }
    const int size = PyArray_DIM(array, 0);
    npy_uint32* data = numpy::ndarray_cast<npy_uint32*>(array);
    {
        gil_release nogil;
        // This is not a great implementation, but LBP spends a tiny fraction
        // of its time here.
        for (int i = 0; i != size; ++i) {
            data[i] = map(data[i], npoints);
        }
    }
    Py_INCREF(array);
    return PyArray_Return(array);
}

// std_like_round mirrors the helper used by the interpolation code:
// round half away from zero, implemented without std::round (C99/C11).
// Call sites pass ``coordinate + 0.5``, exactly as the interpolation code
// does before its own boundary handling.
inline
npy_intp std_like_round(double v) {
    return (v > 0.0) ? static_cast<npy_intp>(std::floor(v + 0.5))
                     : static_cast<npy_intp>(std::ceil(v - 0.5));
}

// Rotation invariant LBP in a single pass.
//
// This reproduces, value for value, the previous implementation which drove
// ``interpolate.shift(..., order=1)`` for every neighbour and built the codes
// in Python. The order-1 spline path rounds the (sub-pixel) sample coordinate
// to an integer before evaluating the interpolation kernel, so each
// neighbour is the single image pixel at the rounded coordinate; pixels whose
// rounded coordinate falls outside the image take the constant border value
// (zero). The neighbour comparison is strictly greater than and neighbour k
// contributes bit k.
//
// The rounded coordinate of axis ``a`` for neighbour ``k`` depends only on
// the coordinate value, so the (per neighbour, per axis) index tables are
// built once and reused for every pixel instead of doing floating point
// rounding inside the hot loop. The rotation-invariant mapping is a table
// lookup once the table is small enough; otherwise it falls back to the
// direct rotation minimum (used for very large point counts).
void transform2d(const PyArrayObject* image,
                 const double* dys, const double* dxs,
                 npy_uint32* output,
                 const npy_intp* yi, const npy_intp* xi,
                 const int H, const int W, const int points,
                 const npy_intp nout) {
    const npy_intp stride0 = PyArray_STRIDE(image, 0);
    const npy_intp stride1 = PyArray_STRIDE(image, 1);
    const char* base = static_cast<const char*>(PyArray_DATA(image));

    // Offset tables, laid out as [coordinate][neighbour] so that all the
    // neighbours of one pixel sit in contiguous memory. Each entry is the
    // byte offset of the rounded sample along that axis, or -1 when the
    // rounded coordinate falls outside the image (constant zero border).
    std::vector<npy_intp> roff(static_cast<size_t>(H) * points);
    std::vector<npy_intp> coff(static_cast<size_t>(W) * points);
    for (int k = 0; k != points; ++k) {
        for (npy_intp i = 0; i != H; ++i) {
            const npy_intp q = std_like_round(static_cast<double>(i) - dys[k] + 0.5);
            roff[static_cast<size_t>(i) * points + k] =
                (q >= 0 && q < H) ? q * stride0 : -1;
        }
        for (npy_intp j = 0; j != W; ++j) {
            const npy_intp q = std_like_round(static_cast<double>(j) - dxs[k] + 0.5);
            coff[static_cast<size_t>(j) * points + k] =
                (q >= 0 && q < W) ? q * stride1 : -1;
        }
    }

    // Canonical-code lookup table: 2**points entries is affordable up to a
    // point; beyond that the direct mapping is cheap enough because the
    // images involved are small tiles.
    const bool use_lut = points <= 20;
    std::vector<npy_uint32> lut;
    if (use_lut) {
        const npy_uint32 table_size = npy_uint32(1) << points;
        lut.resize(table_size);
        for (npy_uint32 v = 0; v != table_size; ++v) {
            lut[v] = map(v, points);
        }
    }

    npy_intp n = 0;
    if (yi == 0) {
        for (npy_intp i = 0; i != H; ++i) {
            const npy_intp* ro = roff.data() + static_cast<size_t>(i) * points;
            const char* center_row = base + i * stride0;
            for (npy_intp j = 0; j != W; ++j, ++n) {
                const npy_intp* co = coff.data() + static_cast<size_t>(j) * points;
                double center;
                std::memcpy(&center, center_row + j * stride1, sizeof(double));
                npy_uint32 code = 0;
                for (int k = 0; k != points; ++k) {
                    double value = 0.0;
                    const npy_intp ro_k = ro[k];
                    const npy_intp co_k = co[k];
                    if (ro_k >= 0 && co_k >= 0) {
                        std::memcpy(&value, base + ro_k + co_k, sizeof(double));
                    }
                    if (value > center) {
                        code |= (npy_uint32(1) << k);
                    }
                }
                output[n] = use_lut ? lut[code] : map(code, points);
            }
        }
    } else {
        for (n = 0; n != nout; ++n) {
            const npy_intp i = yi[n];
            const npy_intp j = xi[n];
            const npy_intp* ro = roff.data() + static_cast<size_t>(i) * points;
            const npy_intp* co = coff.data() + static_cast<size_t>(j) * points;
            double center;
            std::memcpy(&center, base + i * stride0 + j * stride1, sizeof(double));
            npy_uint32 code = 0;
            for (int k = 0; k != points; ++k) {
                double value = 0.0;
                const npy_intp ro_k = ro[k];
                const npy_intp co_k = co[k];
                if (ro_k >= 0 && co_k >= 0) {
                    std::memcpy(&value, base + ro_k + co_k, sizeof(double));
                }
                if (value > center) {
                    code |= (npy_uint32(1) << k);
                }
            }
            output[n] = use_lut ? lut[code] : map(code, points);
        }
    }
}

PyObject* py_transform2d(PyObject* self, PyObject* args) {
    PyArrayObject* image;
    PyArrayObject* dys;
    PyArrayObject* dxs;
    PyArrayObject* output;
    PyObject* yi_obj;
    PyObject* xi_obj;
    int points;
    if (!PyArg_ParseTuple(args, "OOOOOOi", &image, &dys, &dxs, &output,
                          &yi_obj, &xi_obj, &points)) {
        return NULL;
    }
    if (!PyArray_Check(image) || PyArray_TYPE(image) != NPY_DOUBLE ||
            PyArray_NDIM(image) != 2 ||
            !PyArray_Check(dys) || PyArray_TYPE(dys) != NPY_DOUBLE ||
            PyArray_NDIM(dys) != 1 || !PyArray_ISCONTIGUOUS(dys) ||
            !PyArray_Check(dxs) || PyArray_TYPE(dxs) != NPY_DOUBLE ||
            PyArray_NDIM(dxs) != 1 || !PyArray_ISCONTIGUOUS(dxs) ||
            !PyArray_Check(output) || PyArray_TYPE(output) != NPY_UINT32 ||
            PyArray_NDIM(output) != 1 || !PyArray_ISCONTIGUOUS(output) ||
            points < 1 || points > 32 ||
            PyArray_DIM(dys, 0) != points || PyArray_DIM(dxs, 0) != points) {
        PyErr_SetString(PyExc_RuntimeError, TypeErrorMsg);
        return NULL;
    }
    const npy_intp* yi = 0;
    const npy_intp* xi = 0;
    if (yi_obj != Py_None || xi_obj != Py_None) {
        PyArrayObject* yi_arr = reinterpret_cast<PyArrayObject*>(yi_obj);
        PyArrayObject* xi_arr = reinterpret_cast<PyArrayObject*>(xi_obj);
        if (!PyArray_Check(yi_arr) || PyArray_TYPE(yi_arr) != NPY_INTP ||
                PyArray_NDIM(yi_arr) != 1 || !PyArray_ISCONTIGUOUS(yi_arr) ||
                !PyArray_Check(xi_arr) || PyArray_TYPE(xi_arr) != NPY_INTP ||
                PyArray_NDIM(xi_arr) != 1 || !PyArray_ISCONTIGUOUS(xi_arr) ||
                PyArray_DIM(yi_arr, 0) != PyArray_DIM(output, 0) ||
                PyArray_DIM(xi_arr, 0) != PyArray_DIM(output, 0)) {
            PyErr_SetString(PyExc_RuntimeError, TypeErrorMsg);
            return NULL;
        }
        yi = numpy::ndarray_cast<const npy_intp*>(yi_arr);
        xi = numpy::ndarray_cast<const npy_intp*>(xi_arr);
    }
    holdref image_hr(image);
    holdref dys_hr(dys);
    holdref dxs_hr(dxs);
    holdref output_hr(output);
    holdref yi_hr(yi_obj);
    holdref xi_hr(xi_obj);

    const int H = PyArray_DIM(image, 0);
    const int W = PyArray_DIM(image, 1);
    const npy_intp nout = PyArray_DIM(output, 0);
    const double* dys_data = numpy::ndarray_cast<const double*>(dys);
    const double* dxs_data = numpy::ndarray_cast<const double*>(dxs);
    npy_uint32* out_data = numpy::ndarray_cast<npy_uint32*>(output);
    try {
        gil_release nogil;
        transform2d(image, dys_data, dxs_data, out_data, yi, xi,
                    H, W, points, nout);
    } catch (const std::bad_alloc&) {
        PyErr_NoMemory();
        return NULL;
    }
    Py_INCREF(output);
    return PyArray_Return(output);
}


// Enumerate the rotation-invariant (canonical) codes for ``points`` bits.
//
// A code is canonical when it equals the smallest of all its bit rotations,
// which is exactly the set of binary necklaces of length ``points``. They are
// generated in lexicographic (hence ascending numeric) order with the
// Fredricksen-Maiorana algorithm, avoiding the O(2**points) enumeration that
// ``map`` over every code would require.
void necklace_rec(const int t, const int period, const int points,
                  npy_uint32* a, std::vector<npy_uint32>& out) {
    if (t > points) {
        if (points % period == 0) {
            npy_uint32 code = 0;
            for (int i = 1; i <= points; ++i) {
                if (a[i]) {
                    code |= (npy_uint32(1) << (points - i));
                }
            }
            out.push_back(code);
        }
        return;
    }
    a[t] = a[t - period];
    necklace_rec(t + 1, period, points, a, out);
    for (npy_uint32 v = a[t - period] + 1; v <= 1; ++v) {
        a[t] = v;
        necklace_rec(t + 1, t, points, a, out);
    }
}

PyObject* py_canonical(PyObject* self, PyObject* args) {
    int points;
    if (!PyArg_ParseTuple(args, "i", &points) || points < 1 || points > 32) {
        PyErr_SetString(PyExc_RuntimeError, TypeErrorMsg);
        return NULL;
    }
    std::vector<npy_uint32> codes;
    try {
        gil_release nogil;
        npy_uint32 a[34];
        a[0] = 0;
        necklace_rec(1, 1, points, a, codes);
    } catch (const std::bad_alloc&) {
        PyErr_NoMemory();
        return NULL;
    }
    npy_intp dims[1] = { static_cast<npy_intp>(codes.size()) };
    PyObject* result = PyArray_SimpleNew(1, dims, NPY_UINT32);
    if (result == 0) return NULL;
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject*>(result)),
                codes.data(), codes.size() * sizeof(npy_uint32));
    return result;
}


// Histogram already-canonical codes against the sorted canonical code table.
// Returns one float64 counter per canonical code (zero when unseen), which is
// value-for-value the compressed histogram returned by ``lbp`` while using
// O(number of canonical codes) memory instead of a bin per possible code.
PyObject* py_histogram(PyObject* self, PyObject* args) {
    PyArrayObject* codes;
    PyArrayObject* canon;
    if (!PyArg_ParseTuple(args, "OO", &codes, &canon) ||
            !PyArray_Check(codes) || PyArray_TYPE(codes) != NPY_UINT32 ||
            PyArray_NDIM(codes) != 1 || !PyArray_ISCONTIGUOUS(codes) ||
            !PyArray_Check(canon) || PyArray_TYPE(canon) != NPY_UINT32 ||
            PyArray_NDIM(canon) != 1 || !PyArray_ISCONTIGUOUS(canon)) {
        PyErr_SetString(PyExc_RuntimeError, TypeErrorMsg);
        return NULL;
    }
    holdref codes_hr(codes);
    holdref canon_hr(canon);
    const npy_intp ncodes = PyArray_DIM(codes, 0);
    const npy_intp ncanon = PyArray_DIM(canon, 0);
    npy_intp dims[1] = { ncanon };
    PyObject* result = PyArray_SimpleNew(1, dims, NPY_DOUBLE);
    if (result == 0) return NULL;
    PyArrayObject* hist = reinterpret_cast<PyArrayObject*>(result);
    double* hist_data = numpy::ndarray_cast<double*>(hist);
    std::memset(hist_data, 0, sizeof(double) * ncanon);
    const npy_uint32* codes_data = numpy::ndarray_cast<const npy_uint32*>(codes);
    const npy_uint32* canon_data = numpy::ndarray_cast<const npy_uint32*>(canon);
    try {
        gil_release nogil;
        // Codes are already canonical values. When the value range is small
        // enough, count directly into a dense table indexed by code and then
        // project onto the canonical positions; otherwise binary search.
        const npy_uint32 max_code = canon_data[ncanon - 1];
        const npy_uint32 dense_limit = 1u << 18; // 1 MiB of uint32 counters
        if (static_cast<npy_uint64>(max_code) + 1u <= dense_limit) {
            std::vector<npy_uint32> counts(static_cast<size_t>(max_code) + 1u, 0);
            for (npy_intp i = 0; i != ncodes; ++i) {
                ++counts[codes_data[i]];
            }
            for (npy_intp c = 0; c != ncanon; ++c) {
                hist_data[c] = static_cast<double>(counts[canon_data[c]]);
            }
        } else {
            for (npy_intp i = 0; i != ncodes; ++i) {
                const npy_uint32* pos = std::lower_bound(canon_data, canon_data + ncanon, codes_data[i]);
                hist_data[pos - canon_data] += 1.0;
            }
        }
    } catch (const std::bad_alloc&) {
        PyErr_NoMemory();
        return NULL;
    }
    return result;
}


PyMethodDef methods[] = {
  {"map",(PyCFunction)py_map, METH_VARARGS, NULL},
  {"transform2d",(PyCFunction)py_transform2d, METH_VARARGS, NULL},
  {"canonical",(PyCFunction)py_canonical, METH_VARARGS, NULL},
  {"histogram",(PyCFunction)py_histogram, METH_VARARGS, NULL},
  {NULL, NULL,0,NULL},
};

} // namespace

DECLARE_MODULE(_lbp)
