#define NPY_NO_DEPRECATED_API NPY_1_7_API_VERSION
#define Py_LIMITED_API 0x030a00f0

#include <Python.h>
#include <numpy/arrayobject.h>
#include <numpy/npy_math.h>
#include <stdint.h>
#include <string.h>

/* Define docstrings */
static char module_docstring[] = "Fast histogram functioins";
static char _histogram1d_docstring[] = "Compute a 1D histogram";
static char _histogram2d_docstring[] = "Compute a 2D histogram";
static char _histogramdd_docstring[] = "Compute a histogram with arbitrary dimensionality";
static char _histogram1d_weighted_docstring[] = "Compute a weighted 1D histogram";
static char _histogram2d_weighted_docstring[] = "Compute a weighted 2D histogram";
static char _histogramdd_weighted_docstring[] = "Compute a weighted histogram with arbitrary dimensionality";

/* Declare the C functions here. */
static PyObject *_histogram1d(PyObject *self, PyObject *args);
static PyObject *_histogram2d(PyObject *self, PyObject *args);
static PyObject *_histogramdd(PyObject *self, PyObject *args);
static PyObject *_histogram1d_weighted(PyObject *self, PyObject *args);
static PyObject *_histogram2d_weighted(PyObject *self, PyObject *args);
static PyObject *_histogramdd_weighted(PyObject *self, PyObject *args);
static PyObject *_histogramdd_ndarray(PyObject *self, PyObject *args);

/* Define the methods that will be available on the module. */
static PyMethodDef module_methods[] = {
    {"_histogram1d", _histogram1d, METH_VARARGS, _histogram1d_docstring},
    {"_histogram2d", _histogram2d, METH_VARARGS, _histogram2d_docstring},
    {"_histogramdd", _histogramdd, METH_VARARGS, _histogramdd_docstring},
    {"_histogram1d_weighted", _histogram1d_weighted, METH_VARARGS, _histogram1d_weighted_docstring},
    {"_histogram2d_weighted", _histogram2d_weighted, METH_VARARGS, _histogram2d_weighted_docstring},
    {"_histogramdd_weighted", _histogramdd_weighted, METH_VARARGS, _histogramdd_weighted_docstring},
    {"_histogramdd_ndarray", _histogramdd_ndarray, METH_VARARGS, _histogramdd_docstring},
    {NULL, NULL, 0, NULL}
};

/* This is the function that is called on import. */

#define MOD_ERROR_VAL NULL
#define MOD_SUCCESS_VAL(val) val
#define MOD_INIT(name) PyMODINIT_FUNC PyInit_##name(void)
#define MOD_DEF(ob, name, doc, methods) \
        static struct PyModuleDef moduledef = { \
        PyModuleDef_HEAD_INIT, name, doc, -1, methods, }; \
        ob = PyModule_Create(&moduledef);

MOD_INIT(_histogram_core)
{
    PyObject *m;
    MOD_DEF(m, "_histogram_core", module_docstring, module_methods);
    if (m == NULL)
        return MOD_ERROR_VAL;
    import_array();
    return MOD_SUCCESS_VAL(m);
}

static PyObject *_histogram1d(PyObject *self, PyObject *args) {

  long n;
  int ix, nx;
  double xmin, xmax, tx, fnx, normx;
  PyObject *x_obj, *count_obj;
  PyArrayObject *x_array, *count_array;
  npy_intp dims[1];
  double *count;
  NpyIter *iter;
  NpyIter_IterNextFunc *iternext;
  char **dataptr;
  npy_intp *strideptr, *innersizeptr;
  PyArray_Descr *dtype;

  /* Parse the input tuple */
  if (!PyArg_ParseTuple(args, "Oidd", &x_obj, &nx, &xmin, &xmax)) {
    PyErr_SetString(PyExc_TypeError, "Error parsing input");
    return NULL;
  }

  /* Interpret the input objects as `numpy` arrays. */
  x_array = (PyArrayObject *)PyArray_FROM_O(x_obj);

  /* If that didn't work, throw an `Exception`. */
  if (x_array == NULL) {
    PyErr_SetString(PyExc_TypeError, "Couldn't parse the input arrays.");
    Py_XDECREF(x_array);
    return NULL;
  }

  /* How many data points are there? */
  n = (long)PyArray_DIM(x_array, 0);

  /* Build the output array */
  dims[0] = nx;
  count_obj = PyArray_SimpleNew(1, dims, NPY_DOUBLE);
  if (count_obj == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't build output array");
    Py_DECREF(x_array);
    Py_XDECREF(count_obj);
    return NULL;
  }

  count_array = (PyArrayObject *)count_obj;

  PyArray_FILLWBYTE(count_array, 0);

  if (n == 0) {
    Py_DECREF(x_array);
    return count_obj;
  }

  dtype = PyArray_DescrFromType(NPY_DOUBLE);
  iter = NpyIter_New(x_array,
                     NPY_ITER_READONLY | NPY_ITER_EXTERNAL_LOOP | NPY_ITER_BUFFERED,
                     NPY_KEEPORDER, NPY_SAFE_CASTING, dtype);
  Py_DECREF(dtype);
  if (iter == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
    Py_DECREF(x_array);
    Py_DECREF(count_obj);
    return NULL;
  }

  /*
   * The iternext function gets stored in a local variable
   * so it can be called repeatedly in an efficient manner.
   */
  iternext = NpyIter_GetIterNext(iter, NULL);
  if (iternext == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
    NpyIter_Deallocate(iter);
    Py_DECREF(x_array);
    Py_DECREF(count_obj);
    return NULL;
  }

  /* The location of the data pointer which the iterator may update */
  dataptr = NpyIter_GetDataPtrArray(iter);

  /* The location of the stride which the iterator may update */
  strideptr = NpyIter_GetInnerStrideArray(iter);

  /* The location of the inner loop size which the iterator may update */
  innersizeptr = NpyIter_GetInnerLoopSizePtr(iter);

  /* Pre-compute variables for efficiency in the histogram calculation */
  fnx = nx;
  normx = fnx / (xmax - xmin);

  /* Get C array for output array */
  count = (double *)PyArray_DATA(count_array);

  Py_BEGIN_ALLOW_THREADS

  do {

    /* Get the inner loop data/stride/count values */
    npy_intp stride = *strideptr;
    npy_intp size = *innersizeptr;

    /* This is a typical inner loop for NPY_ITER_EXTERNAL_LOOP */
    while (size--) {

      tx = *(double *)dataptr[0];

      if (tx >= xmin && tx < xmax) {
        ix = (tx - xmin) * normx;
        if(ix == nx) ix -= 1;
        count[ix] += 1.;
      }

      dataptr[0] += stride;
    }

  } while (iternext(iter));

  Py_END_ALLOW_THREADS

  NpyIter_Deallocate(iter);

  /* Clean up. */
  Py_DECREF(x_array);

  return count_obj;
}

static PyObject *_histogram2d(PyObject *self, PyObject *args) {

  long n;
  int ix, iy, nx, ny;
  double xmin, xmax, tx, fnx, normx, ymin, ymax, ty, fny, normy;
  PyObject *x_obj, *y_obj, *count_obj;
  PyArrayObject *x_array, *y_array, *count_array, *arrays[2];
  npy_intp dims[2];
  double *count;
  NpyIter *iter;
  NpyIter_IterNextFunc *iternext;
  char **dataptr;
  npy_intp *strideptr, *innersizeptr;
  PyArray_Descr *dtypes[2];
  npy_uint32 op_flags[] = {NPY_ITER_READONLY, NPY_ITER_READONLY};

  /* Parse the input tuple */
  if (!PyArg_ParseTuple(args, "OOiddidd", &x_obj, &y_obj, &nx, &xmin, &xmax, &ny, &ymin, &ymax)) {
    PyErr_SetString(PyExc_TypeError, "Error parsing input");
    return NULL;
  }

  /* Interpret the input objects as `numpy` arrays. */
  x_array = (PyArrayObject *)PyArray_FROM_O(x_obj);
  y_array = (PyArrayObject *)PyArray_FROM_O(y_obj);

  /* If that didn't work, throw an `Exception`. */
  if (x_array == NULL || y_array == NULL) {
    PyErr_SetString(PyExc_TypeError, "Couldn't parse the input arrays.");
    Py_XDECREF(x_array);
    Py_XDECREF(y_array);
    return NULL;
  }

  /* How many data points are there? */
  n = (long)PyArray_DIM(x_array, 0);

  /* Check the dimensions. */
  if (n != (long)PyArray_DIM(y_array, 0)) {
    PyErr_SetString(PyExc_RuntimeError, "Dimension mismatch between x and y");
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    return NULL;
  }

  /* Build the output array */
  dims[0] = nx;
  dims[1] = ny;
  count_obj = PyArray_SimpleNew(2, dims, NPY_DOUBLE);
  if (count_obj == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't build output array");
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    Py_XDECREF(count_obj);
    return NULL;
  }

  count_array = (PyArrayObject *)count_obj;

  PyArray_FILLWBYTE(count_array, 0);

  if (n == 0) {
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    return count_obj;
  }

  arrays[0] = x_array;
  arrays[1] = y_array;
  dtypes[0] = PyArray_DescrFromType(NPY_DOUBLE);
  dtypes[1] = PyArray_DescrFromType(NPY_DOUBLE);
  iter = NpyIter_AdvancedNew(2, arrays,
                             NPY_ITER_EXTERNAL_LOOP | NPY_ITER_BUFFERED,
                             NPY_KEEPORDER, NPY_SAFE_CASTING, op_flags, dtypes,
                             -1, NULL, NULL, 0);
  Py_DECREF(dtypes[0]);
  Py_DECREF(dtypes[1]);
  if (iter == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    Py_DECREF(count_obj);
    return NULL;
  }

  /*
   * The iternext function gets stored in a local variable
   * so it can be called repeatedly in an efficient manner.
   */
  iternext = NpyIter_GetIterNext(iter, NULL);
  if (iternext == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
    NpyIter_Deallocate(iter);
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    Py_DECREF(count_obj);
    return NULL;
  }

  /* The location of the data pointer which the iterator may update */
  dataptr = NpyIter_GetDataPtrArray(iter);

  /* The location of the stride which the iterator may update */
  strideptr = NpyIter_GetInnerStrideArray(iter);

  /* The location of the inner loop size which the iterator may update */
  innersizeptr = NpyIter_GetInnerLoopSizePtr(iter);

  /* Pre-compute variables for efficiency in the histogram calculation */
  fnx = nx;
  fny = ny;
  normx = fnx / (xmax - xmin);
  normy = fny / (ymax - ymin);

  /* Get C array for output array */
  count = (double *)PyArray_DATA(count_array);

  Py_BEGIN_ALLOW_THREADS

  do {

    /* Get the inner loop data/stride/count values */
    npy_intp stride0 = strideptr[0];
    npy_intp stride1 = strideptr[1];
    npy_intp size = *innersizeptr;

    /* This is a typical inner loop for NPY_ITER_EXTERNAL_LOOP */
    while (size--) {

      tx = *(double *)dataptr[0];
      ty = *(double *)dataptr[1];

      if (tx >= xmin && tx < xmax && ty >= ymin && ty < ymax) {
        ix = (tx - xmin) * normx;
        iy = (ty - ymin) * normy;
        if(ix == nx) ix -= 1;
        if(iy == ny) iy -= 1;
        count[iy + ny * ix] += 1.;
      }

      dataptr[0] += stride0;
      dataptr[1] += stride1;
    }

  } while (iternext(iter));

  Py_END_ALLOW_THREADS

  NpyIter_Deallocate(iter);

  /* Clean up. */
  Py_DECREF(x_array);
  Py_DECREF(y_array);

  return count_obj;
}

/* ------------------------------------------------------------------ */
/* Fast arbitrary-dimensional histogramdd.                            */
/*                                                                    */
/* Three layers:                                                      */
/*  1. fh_load / fh_fast_load - exact widening of stored values to    */
/*     double (same conversion the old NpyIter path performed).       */
/*  2. fh_run_kernel - the binning loop.  The production shapes get   */
/*     dedicated tight kernels; everything else uses a generic loop   */
/*     with the loader force-inlined for native numeric dtypes.       */
/*  3. histogramdd_impl (tuple of columns) and                       */
/*     histogramdd_ndarray_impl (one (N, D) array, read directly).    */
/*                                                                    */
/* The binning expression is kept identical to the original C code    */
/* (same double operation order, truncating int cast, and the        */
/* `local == nbins` upper-edge correction).  The range test uses the  */
/* positive form `lo <= tx < hi`, which is equivalent for all         */
/* non-NaN values and additionally excludes NaN samples, matching     */
/* histogram1d/histogram2d.                                           */
/* ------------------------------------------------------------------ */

enum {
    FH_CAT_F32 = 1,
    FH_CAT_F64 = 2,
    FH_CAT_F16 = 3,
    FH_CAT_FLD = 4,
    FH_CAT_I = 5,
    FH_CAT_U = 6
};

/* Compact load modes for the force-inlined fast loader. */
enum {
    LM_F32 = 0,
    LM_F64,
    LM_I1,
    LM_U1,
    LM_I2,
    LM_U2,
    LM_I4,
    LM_U4,
    LM_I8,
    LM_U8,
    LM_GENERIC
};

typedef struct {
    const char *ptr;     /* address of the current C-order element */
    npy_intp stride;     /* byte stride along the first axis */
    int cat;             /* FH_CAT_* */
    int mode;            /* LM_* fast load mode */
    int itemsize;
    int big;             /* stored byte order is big-endian */
    int snd;             /* number of dimensions of the sample array */
    npy_intp *sdims;     /* snd dimensions (single allocation block) */
    npy_intp *sstrides;  /* snd byte strides */
    npy_intp *scoord;    /* snd C-order coordinates */
} FHDim;

static inline uint16_t fh_bswap16(uint16_t x) {
    return (uint16_t)((x >> 8) | (x << 8));
}

static inline uint32_t fh_bswap32(uint32_t x) {
    return ((x & 0xFF000000u) >> 24) |
           ((x & 0x00FF0000u) >> 8) |
           ((x & 0x0000FF00u) << 8) |
           ((x & 0x000000FFu) << 24);
}

static inline uint64_t fh_bswap64(uint64_t x) {
    return ((x & 0xFF00000000000000ULL) >> 56) |
           ((x & 0x00FF000000000000ULL) >> 40) |
           ((x & 0x0000FF0000000000ULL) >> 24) |
           ((x & 0x000000FF00000000ULL) >> 8) |
           ((x & 0x00000000FF000000ULL) << 8) |
           ((x & 0x0000000000FF0000ULL) << 24) |
           ((x & 0x000000000000FF00ULL) << 40) |
           ((x & 0x00000000000000FFULL) << 56);
}

/* Exact IEEE-754 binary16 -> double conversion (matches NumPy's cast). */
static inline double fh_half_to_double(uint16_t h) {
    uint64_t sign = (uint64_t)(h & 0x8000u) << 48;
    uint32_t exp = (h >> 10) & 0x1fu;
    uint32_t mant = h & 0x03ffu;
    uint64_t u;

    if (exp == 0) {
        if (mant == 0) {
            u = sign;
        } else {
            int shift = 0;
            while ((mant & 0x0400u) == 0) {
                mant <<= 1;
                shift++;
            }
            mant &= 0x03ffu;
            u = sign | ((uint64_t)(1009 - shift) << 52) |
                ((uint64_t)mant << 42);
        }
    } else if (exp == 31) {
        u = sign | (0x7ffULL << 52) | ((uint64_t)mant << 42);
    } else {
        u = sign | ((uint64_t)(exp + (1023 - 15)) << 52) |
            ((uint64_t)mant << 42);
    }

    double value;
    memcpy(&value, &u, sizeof(value));
    return value;
}

/* Full loader for big-endian / float16 / long double / unusual integers. */
static double fh_load(const FHDim *d, const char *p) {
    switch (d->cat) {
        case FH_CAT_F32: {
            uint32_t u;
            memcpy(&u, p, sizeof(u));
            if (d->big) {
                u = fh_bswap32(u);
            }
            float value;
            memcpy(&value, &u, sizeof(value));
            return (double)value;
        }
        case FH_CAT_F64: {
            uint64_t u;
            memcpy(&u, p, sizeof(u));
            if (d->big) {
                u = fh_bswap64(u);
            }
            double value;
            memcpy(&value, &u, sizeof(value));
            return value;
        }
        case FH_CAT_F16: {
            uint16_t u;
            memcpy(&u, p, sizeof(u));
            if (d->big) {
                u = fh_bswap16(u);
            }
            return fh_half_to_double(u);
        }
        case FH_CAT_FLD: {
            long double value = 0.0L;
            size_t size = (size_t)d->itemsize;
            if (size > sizeof(long double)) {
                size = sizeof(long double);
            }
            memcpy(&value, p, size);
            return (double)value;
        }
        case FH_CAT_I:
        case FH_CAT_U: {
            int size = d->itemsize;
            if (!d->big) {
                switch (size) {
                    case 1: {
                        uint8_t u;
                        memcpy(&u, p, 1);
                        return d->cat == FH_CAT_I ? (double)(int8_t)u
                                                  : (double)u;
                    }
                    case 2: {
                        uint16_t u;
                        memcpy(&u, p, 2);
                        return d->cat == FH_CAT_I ? (double)(int16_t)u
                                                  : (double)u;
                    }
                    case 4: {
                        uint32_t u;
                        memcpy(&u, p, 4);
                        return d->cat == FH_CAT_I ? (double)(int32_t)u
                                                  : (double)u;
                    }
                    case 8: {
                        uint64_t u;
                        memcpy(&u, p, 8);
                        if (d->cat == FH_CAT_I) {
                            int64_t s;
                            memcpy(&s, &u, sizeof(s));
                            return (double)s;
                        }
                        return (double)u;
                    }
                }
            }
            uint64_t bits = 0;
            for (int b = 0; b < size && b < 8; b++) {
                bits = (bits << 8) | (unsigned char)p[b];
            }
            if (d->cat == FH_CAT_I) {
                int width = size * 8;
                if (width < 64 && (bits & (1ULL << (width - 1)))) {
                    bits |= ~((1ULL << width) - 1);
                }
                int64_t s;
                memcpy(&s, &bits, sizeof(s));
                return (double)s;
            }
            return (double)bits;
        }
    }
    return 0.0;
}

/* Force-inlined typed load for the common native numeric dtypes. */
static inline __attribute__((always_inline)) double
fh_fast_load(int mode, const char *p) {
    switch (mode) {
        case LM_F32: {
            float v;
            memcpy(&v, p, sizeof(v));
            return (double)v;
        }
        case LM_F64: {
            double v;
            memcpy(&v, p, sizeof(v));
            return v;
        }
        case LM_I1: {
            int8_t v;
            memcpy(&v, p, 1);
            return (double)v;
        }
        case LM_U1: {
            uint8_t v;
            memcpy(&v, p, 1);
            return (double)v;
        }
        case LM_I2: {
            int16_t v;
            memcpy(&v, p, sizeof(v));
            return (double)v;
        }
        case LM_U2: {
            uint16_t v;
            memcpy(&v, p, sizeof(v));
            return (double)v;
        }
        case LM_I4: {
            int32_t v;
            memcpy(&v, p, sizeof(v));
            return (double)v;
        }
        case LM_U4: {
            uint32_t v;
            memcpy(&v, p, sizeof(v));
            return (double)v;
        }
        case LM_I8: {
            int64_t v;
            memcpy(&v, p, sizeof(v));
            return (double)v;
        }
        case LM_U8: {
            uint64_t v;
            memcpy(&v, p, sizeof(v));
            return (double)v;
        }
        default:
            return 0.0;
    }
}

static int fh_native_mode(const FHDim *d) {
    if (d->big || d->snd != 1) {
        return LM_GENERIC;
    }
    switch (d->cat) {
        case FH_CAT_F32:
            return LM_F32;
        case FH_CAT_F64:
            return LM_F64;
        case FH_CAT_I:
            switch (d->itemsize) {
                case 1: return LM_I1;
                case 2: return LM_I2;
                case 4: return LM_I4;
                case 8: return LM_I8;
                default: return LM_GENERIC;
            }
        case FH_CAT_U:
            switch (d->itemsize) {
                case 1: return LM_U1;
                case 2: return LM_U2;
                case 4: return LM_U4;
                case 8: return LM_U8;
                default: return LM_GENERIC;
            }
        default:
            return LM_GENERIC;
    }
}

/* Describe one coordinate (or weight) array for direct strided access. */
static int fh_init_dim(PyArrayObject *a, FHDim *d) {
    PyArray_Descr *dtype = PyArray_DESCR(a);
    int type = PyArray_TYPE(a);

    memset(d, 0, sizeof(*d));
    d->itemsize = (int)PyArray_ITEMSIZE(a);
    d->big = (dtype->byteorder == '>');
    d->ptr = (const char *)PyArray_DATA(a);
    d->snd = PyArray_NDIM(a);
    d->stride = d->snd >= 1 ? (npy_intp)PyArray_STRIDE(a, 0) : 0;

    switch (type) {
        case NPY_FLOAT:
            d->cat = FH_CAT_F32;
            break;
        case NPY_DOUBLE:
            d->cat = FH_CAT_F64;
            break;
        case NPY_HALF:
            d->cat = FH_CAT_F16;
            break;
        case NPY_LONGDOUBLE:
            d->cat = FH_CAT_FLD;
            break;
        default:
            if (dtype->kind == 'i') {
                d->cat = FH_CAT_I;
            } else if (dtype->kind == 'u') {
                d->cat = FH_CAT_U;
            } else {
                return -1;
            }
            break;
    }
    d->mode = fh_native_mode(d);

    if (d->snd > 1) {
        npy_intp *block = (npy_intp *)malloc(
            (size_t)3 * (size_t)d->snd * sizeof(npy_intp));
        if (block == NULL) {
            PyErr_NoMemory();
            return -1;
        }
        d->sdims = block;
        d->sstrides = block + d->snd;
        d->scoord = block + 2 * d->snd;
        for (int ax = 0; ax < d->snd; ax++) {
            d->sdims[ax] = PyArray_DIM(a, ax);
            d->sstrides[ax] = PyArray_STRIDE(a, ax);
            d->scoord[ax] = 0;
        }
    }
    return 0;
}

/* Describe column `col` of a single 2-D (N, D) array as a 1-D series. */
static void fh_init_column_2d(PyArrayObject *a, int col, FHDim *d) {
    PyArray_Descr *dtype = PyArray_DESCR(a);
    memset(d, 0, sizeof(*d));
    d->itemsize = (int)PyArray_ITEMSIZE(a);
    d->big = (dtype->byteorder == '>');
    d->cat = (PyArray_TYPE(a) == NPY_FLOAT) ? FH_CAT_F32
           : (PyArray_TYPE(a) == NPY_DOUBLE) ? FH_CAT_F64
           : (PyArray_TYPE(a) == NPY_HALF) ? FH_CAT_F16
           : (PyArray_TYPE(a) == NPY_LONGDOUBLE) ? FH_CAT_FLD
           : dtype->kind == 'i' ? FH_CAT_I
           : dtype->kind == 'u' ? FH_CAT_U : FH_CAT_F64;
    d->snd = 1;
    /* Element (k, col) lives at data + col*stride[1] + k*stride[0]. */
    d->ptr = (const char *)PyArray_DATA(a) +
             (npy_intp)col * PyArray_STRIDE(a, 1);
    d->stride = (npy_intp)PyArray_STRIDE(a, 0);
    d->mode = fh_native_mode(d);
}

/* Advance the cursor to the next element in C order. */
static inline void fh_advance(FHDim *d) {
    if (d->snd == 1) {
        d->ptr += d->stride;
        return;
    }

    int ax = d->snd - 1;
    d->ptr += d->sstrides[ax];
    d->scoord[ax]++;
    if (d->scoord[ax] < d->sdims[ax]) {
        return;
    }
    d->scoord[ax] = 0;
    d->ptr -= d->sdims[ax] * d->sstrides[ax];

    for (ax = d->snd - 2; ax >= 0; ax--) {
        d->scoord[ax]++;
        d->ptr += d->sstrides[ax];
        if (d->scoord[ax] < d->sdims[ax]) {
            return;
        }
        d->scoord[ax] = 0;
        d->ptr -= d->sdims[ax] * d->sstrides[ax];
    }
}

static void fh_free_dim(FHDim *d) {
    if (d != NULL) {
        free(d->sdims);
    }
}

/* Apply one dimension's binning decision; identical arithmetic to the
 * original loop (including the truncating cast and the == nbins fixup). */
#define FH_STEP(dim_index, tx, bin_idx, in_range)                            \
    do {                                                                     \
        if ((tx) >= range_min[dim_index] &&                                  \
            (tx) < range_max[dim_index]) {                                   \
            double fh_local = ((tx) - range_min[dim_index]) *               \
                              norms[dim_index];                              \
            int fh_li = (int)fh_local;                                        \
            if (fh_li == (int)dims[dim_index]) {                             \
                fh_li -= 1;                                                  \
            }                                                                 \
            (bin_idx) += bin_stride[dim_index] * (npy_intp)fh_li;            \
        } else {                                                             \
            (in_range) = 0;                                                  \
        }                                                                    \
    } while (0)

/* Generic loop: handles mixed dtypes, big-endian, and N-D coordinate arrays. */
static void fh_run_generic(FHDim *cols, int ndim, npy_intp nobs,
                          double *count, const double *range_min,
                          const double *range_max, const double *norms,
                          const npy_intp *dims, const npy_intp *bin_stride,
                          FHDim *weight_col, int weighted) {
    for (npy_intp k = 0; k < nobs; k++) {
        npy_intp bin_idx = 0;
        int in_range = 1;

        for (int i = 0; i < ndim; i++) {
            FHDim *c = &cols[i];
            double tx = (c->mode == LM_GENERIC)
                        ? fh_load(c, c->ptr)
                        : fh_fast_load(c->mode, c->ptr);
            fh_advance(c);
            FH_STEP(i, tx, bin_idx, in_range);
        }

        if (weighted) {
            double tw = fh_load(weight_col, weight_col->ptr);
            fh_advance(weight_col);
            if (in_range) {
                count[bin_idx] += tw;
            }
        } else if (in_range) {
            count[bin_idx] += 1.0;
        }
    }
}

/* Dedicated kernel for the reader's (N, 3) float32 events (form A). */
static void fh_kernel_f32_d3(const FHDim *c, npy_intp nobs, double *count,
                             const double *range_min, const double *range_max,
                             const double *norms, const npy_intp *dims,
                             const npy_intp *bin_stride) {
    const char *p0 = c[0].ptr;
    const char *p1 = c[1].ptr;
    const char *p2 = c[2].ptr;
    npy_intp s0 = c[0].stride;
    npy_intp s1 = c[1].stride;
    npy_intp s2 = c[2].stride;

    for (npy_intp k = 0; k < nobs; k++) {
        double t0 = (double)(*(const float *)p0);
        double t1 = (double)(*(const float *)p1);
        double t2 = (double)(*(const float *)p2);
        p0 += s0;
        p1 += s1;
        p2 += s2;

        npy_intp bin_idx = 0;
        int in_range = 1;
        FH_STEP(0, t0, bin_idx, in_range);
        FH_STEP(1, t1, bin_idx, in_range);
        FH_STEP(2, t2, bin_idx, in_range);
        if (in_range) {
            count[bin_idx] += 1.0;
        }
    }
}

/* Dedicated kernel for two float64 column views (form B). */
static void fh_kernel_f64_d2(const FHDim *c, npy_intp nobs, double *count,
                             const double *range_min, const double *range_max,
                             const double *norms, const npy_intp *dims,
                             const npy_intp *bin_stride) {
    const char *p0 = c[0].ptr;
    const char *p1 = c[1].ptr;
    npy_intp s0 = c[0].stride;
    npy_intp s1 = c[1].stride;

    for (npy_intp k = 0; k < nobs; k++) {
        double t0 = *(const double *)p0;
        double t1 = *(const double *)p1;
        p0 += s0;
        p1 += s1;

        npy_intp bin_idx = 0;
        int in_range = 1;
        FH_STEP(0, t0, bin_idx, in_range);
        FH_STEP(1, t1, bin_idx, in_range);
        if (in_range) {
            count[bin_idx] += 1.0;
        }
    }
}

/* Dedicated kernel for (N, 2) float32 views (e.g. two columns of an event). */
static void fh_kernel_f32_d2(const FHDim *c, npy_intp nobs, double *count,
                             const double *range_min, const double *range_max,
                             const double *norms, const npy_intp *dims,
                             const npy_intp *bin_stride) {
    const char *p0 = c[0].ptr;
    const char *p1 = c[1].ptr;
    npy_intp s0 = c[0].stride;
    npy_intp s1 = c[1].stride;

    for (npy_intp k = 0; k < nobs; k++) {
        double t0 = (double)(*(const float *)p0);
        double t1 = (double)(*(const float *)p1);
        p0 += s0;
        p1 += s1;

        npy_intp bin_idx = 0;
        int in_range = 1;
        FH_STEP(0, t0, bin_idx, in_range);
        FH_STEP(1, t1, bin_idx, in_range);
        if (in_range) {
            count[bin_idx] += 1.0;
        }
    }
}

static void fh_run_kernel(FHDim *cols, int ndim, npy_intp nobs,
                          double *count, const double *range_min,
                          const double *range_max, const double *norms,
                          const npy_intp *dims, const npy_intp *bin_stride,
                          FHDim *weight_col, int weighted) {
    if (!weighted) {
        if (ndim == 3 && cols[0].mode == LM_F32 && cols[1].mode == LM_F32 &&
            cols[2].mode == LM_F32) {
            fh_kernel_f32_d3(cols, nobs, count, range_min, range_max, norms,
                             dims, bin_stride);
            return;
        }
        if (ndim == 2 && cols[0].mode == LM_F64 && cols[1].mode == LM_F64) {
            fh_kernel_f64_d2(cols, nobs, count, range_min, range_max, norms,
                             dims, bin_stride);
            return;
        }
        if (ndim == 2 && cols[0].mode == LM_F32 && cols[1].mode == LM_F32) {
            fh_kernel_f32_d2(cols, nobs, count, range_min, range_max, norms,
                             dims, bin_stride);
            return;
        }
    }
    fh_run_generic(cols, ndim, nobs, count, range_min, range_max, norms, dims,
                   bin_stride, weight_col, weighted);
}

#undef FH_STEP

/* Parse the Python list/tuple of bin counts into C array `dims`. */
static int fh_parse_bins(PyObject *bins_obj, int ndim, npy_intp *dims) {
    for (int i = 0; i < ndim; i++) {
        PyObject *bin_item = PySequence_GetItem(bins_obj, i);
        Py_ssize_t bin_value;
        if (bin_item == NULL) {
            return -1;
        }
        bin_value = PyLong_AsSsize_t(bin_item);
        Py_DECREF(bin_item);
        if (bin_value == -1 && PyErr_Occurred()) {
            return -1;
        }
        dims[i] = (npy_intp)bin_value;
    }
    return 0;
}

/* Parse the sequence of (min, max) pairs and precompute norms. */
static int fh_parse_range(PyObject *range_obj, int ndim,
                          double *range_min, double *range_max,
                          double *norms, const npy_intp *dims) {
    for (int i = 0; i < ndim; i++) {
        PyObject *pair = PySequence_GetItem(range_obj, i);
        PyObject *lo_obj, *hi_obj;
        if (pair == NULL) {
            return -1;
        }
        lo_obj = PySequence_GetItem(pair, 0);
        hi_obj = PySequence_GetItem(pair, 1);
        Py_DECREF(pair);
        if (lo_obj == NULL || hi_obj == NULL) {
            Py_XDECREF(lo_obj);
            Py_XDECREF(hi_obj);
            return -1;
        }
        range_min[i] = PyFloat_AsDouble(lo_obj);
        range_max[i] = PyFloat_AsDouble(hi_obj);
        Py_DECREF(lo_obj);
        Py_DECREF(hi_obj);
        if (range_min[i] == -1.0 && PyErr_Occurred()) {
            return -1;
        }
        norms[i] = (double)dims[i] / (range_max[i] - range_min[i]);
    }
    return 0;
}

static void fh_build_strides(int ndim, const npy_intp *dims,
                             npy_intp *bin_stride) {
    for (int i = 0; i < ndim; i++) {
        bin_stride[i] = 1;
    }
    for (int i = ndim - 1; i > 0; i--) {
        bin_stride[i - 1] = bin_stride[i] * dims[i];
    }
}

static PyObject *fh_new_output(int ndim, const npy_intp *dims,
                              double **count_out) {
    PyObject *count_obj = PyArray_SimpleNew(ndim, dims, NPY_DOUBLE);
    if (count_obj == NULL) {
        return NULL;
    }
    PyArray_FILLWBYTE((PyArrayObject *)count_obj, 0);
    *count_out = (double *)PyArray_DATA((PyArrayObject *)count_obj);
    return count_obj;
}

/* Shared tuple-of-columns implementation (the histogramdd() contract for
 * tuple/list inputs and normalized 1-D arrays). */
static PyObject *histogramdd_impl(PyObject *sample_obj, PyObject *bins_obj,
                                  PyObject *range_obj,
                                  PyObject *weights_obj) {
    int ndim = (int)PyTuple_Size(sample_obj);
    if (ndim < 0) {
        return NULL;
    }
    if (ndim == 0) {
        return PyArray_SimpleNew(0, NULL, NPY_DOUBLE);
    }

    PyArrayObject **arrays = NULL;
    FHDim *cols = NULL;
    FHDim weight_col;
    int weighted = (weights_obj != NULL);
    PyArrayObject *weight_array = NULL;
    npy_intp *dims = NULL;
    double *range_min = NULL;
    double *range_max = NULL;
    double *norms = NULL;
    npy_intp *bin_stride = NULL;
    double *count = NULL;
    PyObject *count_obj = NULL;
    npy_intp n;
    npy_intp nobs;
    int i;

    memset(&weight_col, 0, sizeof(weight_col));

    arrays = (PyArrayObject **)calloc((size_t)ndim, sizeof(PyArrayObject *));
    cols = (FHDim *)calloc((size_t)ndim, sizeof(FHDim));
    dims = (npy_intp *)malloc((size_t)ndim * sizeof(npy_intp));
    range_min = (double *)malloc((size_t)ndim * sizeof(double));
    range_max = (double *)malloc((size_t)ndim * sizeof(double));
    norms = (double *)malloc((size_t)ndim * sizeof(double));
    bin_stride = (npy_intp *)malloc((size_t)ndim * sizeof(npy_intp));

    if (arrays == NULL || cols == NULL || dims == NULL || range_min == NULL ||
        range_max == NULL || norms == NULL || bin_stride == NULL) {
        PyErr_NoMemory();
        goto cleanup;
    }

    for (i = 0; i < ndim; i++) {
        PyObject *item = PyTuple_GetItem(sample_obj, i);
        if (item == NULL) {
            goto cleanup;
        }
        arrays[i] = (PyArrayObject *)PyArray_FROM_O(item);
        if (arrays[i] == NULL) {
            PyErr_SetString(PyExc_TypeError,
                            "Couldn't parse at least one of the input arrays.");
            goto cleanup;
        }
        if (fh_init_dim(arrays[i], &cols[i]) < 0) {
            PyErr_SetString(PyExc_TypeError,
                            "input is not or cannot be converted to a numerical array");
            goto cleanup;
        }
    }

    if (fh_parse_bins(bins_obj, ndim, dims) < 0 ||
        fh_parse_range(range_obj, ndim, range_min, range_max, norms, dims) < 0) {
        goto cleanup;
    }
    fh_build_strides(ndim, dims, bin_stride);

    n = (npy_intp)PyArray_DIM(arrays[0], 0);
    for (i = 0; i < ndim; i++) {
        if ((npy_intp)PyArray_DIM(arrays[i], 0) != n) {
            PyErr_SetString(PyExc_RuntimeError,
                            "Lengths of sample arrays do not match.");
            goto cleanup;
        }
    }

    if (weighted) {
        weight_array = (PyArrayObject *)PyArray_FROM_O(weights_obj);
        if (weight_array == NULL) {
            PyErr_SetString(PyExc_TypeError,
                            "Couldn't parse at least one of the input arrays.");
            goto cleanup;
        }
        if ((npy_intp)PyArray_DIM(weight_array, 0) != n) {
            PyErr_SetString(PyExc_RuntimeError,
                            "Lengths of sample and/or weight arrays do not match.");
            goto cleanup;
        }
        if (fh_init_dim(weight_array, &weight_col) < 0) {
            PyErr_SetString(PyExc_TypeError,
                            "weights is not or cannot be converted to a numerical array");
            goto cleanup;
        }
    }

    count_obj = fh_new_output(ndim, dims, &count);
    if (count_obj == NULL) {
        goto cleanup;
    }

    nobs = (npy_intp)PyArray_SIZE(arrays[0]);
    fh_run_kernel(cols, ndim, nobs, count, range_min, range_max, norms, dims,
                  bin_stride, &weight_col, weighted);

cleanup:
    for (i = 0; i < ndim; i++) {
        if (arrays != NULL && arrays[i] != NULL) {
            Py_XDECREF(arrays[i]);
        }
        fh_free_dim(cols ? &cols[i] : NULL);
    }
    fh_free_dim(&weight_col);
    Py_XDECREF(weight_array);
    free(arrays);
    free(cols);
    free(dims);
    free(range_min);
    free(range_max);
    free(norms);
    free(bin_stride);

    if (count_obj != NULL && PyErr_Occurred()) {
        Py_DECREF(count_obj);
        return NULL;
    }
    return count_obj;
}

/* Direct (N, D) ndarray entry: reads the event block without the Python
 * transpose/tuple normalization. */
static PyObject *histogramdd_ndarray_impl(PyObject *sample_obj,
                                          PyObject *bins_obj,
                                          PyObject *range_obj,
                                          PyObject *weights_obj) {
    PyArrayObject *sample_array = (PyArrayObject *)PyArray_FROM_O(sample_obj);
    FHDim *cols = NULL;
    FHDim weight_col;
    int weighted = (weights_obj != NULL && weights_obj != Py_None);
    PyArrayObject *weight_array = NULL;
    npy_intp *dims = NULL;
    double *range_min = NULL;
    double *range_max = NULL;
    double *norms = NULL;
    npy_intp *bin_stride = NULL;
    double *count = NULL;
    PyObject *count_obj = NULL;
    npy_intp nobs;
    int ndim;
    int i;

    memset(&weight_col, 0, sizeof(weight_col));

    if (sample_array == NULL) {
        PyErr_SetString(PyExc_TypeError,
                        "Couldn't parse at least one of the input arrays.");
        return NULL;
    }
    if (PyArray_NDIM(sample_array) != 2) {
        PyErr_SetString(PyExc_TypeError,
                        "histogramdd ndarray sample must be two-dimensional");
        Py_DECREF(sample_array);
        return NULL;
    }

    ndim = (int)PyArray_DIM(sample_array, 1);
    nobs = (npy_intp)PyArray_DIM(sample_array, 0);

    cols = (FHDim *)calloc((size_t)ndim, sizeof(FHDim));
    dims = (npy_intp *)malloc((size_t)ndim * sizeof(npy_intp));
    range_min = (double *)malloc((size_t)ndim * sizeof(double));
    range_max = (double *)malloc((size_t)ndim * sizeof(double));
    norms = (double *)malloc((size_t)ndim * sizeof(double));
    bin_stride = (npy_intp *)malloc((size_t)ndim * sizeof(npy_intp));

    if (cols == NULL || dims == NULL || range_min == NULL || range_max == NULL ||
        norms == NULL || bin_stride == NULL) {
        PyErr_NoMemory();
        goto cleanup_nd;
    }

    for (i = 0; i < ndim; i++) {
        fh_init_column_2d(sample_array, i, &cols[i]);
    }

    if (fh_parse_bins(bins_obj, ndim, dims) < 0 ||
        fh_parse_range(range_obj, ndim, range_min, range_max, norms, dims) < 0) {
        goto cleanup_nd;
    }
    fh_build_strides(ndim, dims, bin_stride);

    if (weighted) {
        weight_array = (PyArrayObject *)PyArray_FROM_O(weights_obj);
        if (weight_array == NULL) {
            PyErr_SetString(PyExc_TypeError,
                            "Couldn't parse at least one of the input arrays.");
            goto cleanup_nd;
        }
        if ((npy_intp)PyArray_DIM(weight_array, 0) != nobs) {
            PyErr_SetString(PyExc_RuntimeError,
                            "Lengths of sample and/or weight arrays do not match.");
            goto cleanup_nd;
        }
        if (fh_init_dim(weight_array, &weight_col) < 0) {
            PyErr_SetString(PyExc_TypeError,
                            "weights is not or cannot be converted to a numerical array");
            goto cleanup_nd;
        }
    }

    count_obj = fh_new_output(ndim, dims, &count);
    if (count_obj == NULL) {
        goto cleanup_nd;
    }

    fh_run_kernel(cols, ndim, nobs, count, range_min, range_max, norms, dims,
                  bin_stride, &weight_col, weighted);

cleanup_nd:
    for (i = 0; i < ndim; i++) {
        fh_free_dim(cols ? &cols[i] : NULL);
    }
    fh_free_dim(&weight_col);
    Py_XDECREF(weight_array);
    Py_XDECREF(sample_array);
    free(cols);
    free(dims);
    free(range_min);
    free(range_max);
    free(norms);
    free(bin_stride);

    if (count_obj != NULL && PyErr_Occurred()) {
        Py_DECREF(count_obj);
        return NULL;
    }
    return count_obj;
}

static PyObject *_histogramdd(PyObject *self, PyObject *args) {
    PyObject *sample_obj, *bins_obj, *range_obj;

    if (!PyArg_ParseTuple(args, "OOO", &sample_obj, &bins_obj, &range_obj)) {
        PyErr_SetString(PyExc_TypeError, "Error parsing input");
        return NULL;
    }
    return histogramdd_impl(sample_obj, bins_obj, range_obj, NULL);
}

static PyObject *_histogramdd_weighted(PyObject *self, PyObject *args) {
    PyObject *sample_obj, *bins_obj, *range_obj, *weights_obj;

    if (!PyArg_ParseTuple(args, "OOOO", &sample_obj, &bins_obj, &range_obj,
                          &weights_obj)) {
        PyErr_SetString(PyExc_TypeError, "Error parsing input");
        return NULL;
    }
    return histogramdd_impl(sample_obj, bins_obj, range_obj, weights_obj);
}

static PyObject *_histogramdd_ndarray(PyObject *self, PyObject *args) {
    PyObject *sample_obj, *bins_obj, *range_obj, *weights_obj;

    if (!PyArg_ParseTuple(args, "OOOO", &sample_obj, &bins_obj, &range_obj,
                          &weights_obj)) {
        PyErr_SetString(PyExc_TypeError, "Error parsing input");
        return NULL;
    }
    return histogramdd_ndarray_impl(sample_obj, bins_obj, range_obj, weights_obj);
}

static PyObject *_histogram1d_weighted(PyObject *self, PyObject *args) {

  long n;
  int ix, nx;
  double xmin, xmax, tx, tw, fnx, normx;
  PyObject *x_obj, *w_obj, *count_obj;
  PyArrayObject *x_array, *w_array, *count_array, *arrays[2];
  npy_intp dims[1];
  double *count;
  NpyIter *iter;
  NpyIter_IterNextFunc *iternext;
  char **dataptr;
  npy_intp *strideptr, *innersizeptr;
  PyArray_Descr *dtypes[2];
  npy_uint32 op_flags[] = {NPY_ITER_READONLY, NPY_ITER_READONLY};

  /* Parse the input tuple */
  if (!PyArg_ParseTuple(args, "OOidd", &x_obj, &w_obj, &nx, &xmin, &xmax)) {
    PyErr_SetString(PyExc_TypeError, "Error parsing input");
    return NULL;
  }

  /* Interpret the input objects as `numpy` arrays. */
  x_array = (PyArrayObject *)PyArray_FROM_O(x_obj);
  w_array = (PyArrayObject *)PyArray_FROM_O(w_obj);

  /* If that didn't work, throw an `Exception`. */
  if (x_array == NULL || w_array == NULL) {
    PyErr_SetString(PyExc_TypeError, "Couldn't parse the input arrays.");
    Py_XDECREF(x_array);
    Py_XDECREF(w_array);
    return NULL;
  }

  /* How many data points are there? */
  n = (long)PyArray_DIM(x_array, 0);

  /* Check the dimensions. */
  if (n != (long)PyArray_DIM(w_array, 0)) {
    PyErr_SetString(PyExc_RuntimeError, "Dimension mismatch between x and w");
    Py_DECREF(x_array);
    Py_DECREF(w_array);
    return NULL;
  }

  /* Build the output array */
  dims[0] = nx;
  count_obj = PyArray_SimpleNew(1, dims, NPY_DOUBLE);
  if (count_obj == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't build output array");
    Py_DECREF(x_array);
    Py_DECREF(w_array);
    Py_XDECREF(count_obj);
    return NULL;
  }

  count_array = (PyArrayObject *)count_obj;

  PyArray_FILLWBYTE(count_array, 0);

  if (n == 0) {
    Py_DECREF(x_array);
    Py_DECREF(w_array);
    return count_obj;
  }

  arrays[0] = x_array;
  arrays[1] = w_array;
  dtypes[0] = PyArray_DescrFromType(NPY_DOUBLE);
  dtypes[1] = PyArray_DescrFromType(NPY_DOUBLE);
  iter = NpyIter_AdvancedNew(2, arrays,
                             NPY_ITER_EXTERNAL_LOOP | NPY_ITER_BUFFERED,
                             NPY_KEEPORDER, NPY_SAFE_CASTING, op_flags, dtypes,
                             -1, NULL, NULL, 0);
  Py_DECREF(dtypes[0]);
  Py_DECREF(dtypes[1]);
  if (iter == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
    Py_DECREF(x_array);
    Py_DECREF(w_array);
    Py_DECREF(count_obj);
    return NULL;
  }

  /*
   * The iternext function gets stored in a local variable
   * so it can be called repeatedly in an efficient manner.
   */
  iternext = NpyIter_GetIterNext(iter, NULL);
  if (iternext == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
    NpyIter_Deallocate(iter);
    Py_DECREF(x_array);
    Py_DECREF(w_array);
    Py_DECREF(count_obj);
    return NULL;
  }

  /* The location of the data pointer which the iterator may update */
  dataptr = NpyIter_GetDataPtrArray(iter);

  /* The location of the stride which the iterator may update */
  strideptr = NpyIter_GetInnerStrideArray(iter);

  /* The location of the inner loop size which the iterator may update */
  innersizeptr = NpyIter_GetInnerLoopSizePtr(iter);

  /* Pre-compute variables for efficiency in the histogram calculation */
  fnx = nx;
  normx = fnx / (xmax - xmin);

  /* Get C array for output array */
  count = (double *)PyArray_DATA(count_array);

  Py_BEGIN_ALLOW_THREADS

  do {

    /* Get the inner loop data/stride/count values */
    npy_intp stride0 = strideptr[0];
    npy_intp stride1 = strideptr[1];
    npy_intp size = *innersizeptr;

    /* This is a typical inner loop for NPY_ITER_EXTERNAL_LOOP */
    while (size--) {

      tx = *(double *)dataptr[0];
      tw = *(double *)dataptr[1];

      if (tx >= xmin && tx < xmax) {
        ix = (tx - xmin) * normx;
        if(ix == nx) ix -= 1;
        count[ix] += tw;
      }

      dataptr[0] += stride0;
      dataptr[1] += stride1;
    }

  } while (iternext(iter));

  Py_END_ALLOW_THREADS

  NpyIter_Deallocate(iter);

  /* Clean up. */
  Py_DECREF(x_array);
  Py_DECREF(w_array);

  return count_obj;
}

static PyObject *_histogram2d_weighted(PyObject *self, PyObject *args) {

  long n;
  int ix, iy, nx, ny;
  double xmin, xmax, tx, fnx, normx, ymin, ymax, ty, fny, normy, tw;
  PyObject *x_obj, *y_obj, *w_obj, *count_obj;
  PyArrayObject *x_array, *y_array, *w_array, *count_array, *arrays[3];
  npy_intp dims[2];
  double *count;
  NpyIter *iter;
  NpyIter_IterNextFunc *iternext;
  char **dataptr;
  npy_intp *strideptr, *innersizeptr;
  PyArray_Descr *dtypes[3];
  npy_uint32 op_flags[] = {NPY_ITER_READONLY, NPY_ITER_READONLY, NPY_ITER_READONLY};

  /* Parse the input tuple */
  if (!PyArg_ParseTuple(args, "OOOiddidd", &x_obj, &y_obj, &w_obj, &nx, &xmin, &xmax, &ny, &ymin, &ymax)) {
    PyErr_SetString(PyExc_TypeError, "Error parsing input");
    return NULL;
  }

  /* Interpret the input objects as `numpy` arrays. */
  x_array = (PyArrayObject *)PyArray_FROM_O(x_obj);
  y_array = (PyArrayObject *)PyArray_FROM_O(y_obj);
  w_array = (PyArrayObject *)PyArray_FROM_O(w_obj);

  /* If that didn't work, throw an `Exception`. */
  if (x_array == NULL || y_array == NULL || w_array == NULL) {
    PyErr_SetString(PyExc_TypeError, "Couldn't parse the input arrays.");
    Py_XDECREF(x_array);
    Py_XDECREF(y_array);
    Py_XDECREF(w_array);
    return NULL;
  }

  /* How many data points are there? */
  n = (long)PyArray_DIM(x_array, 0);

  /* Check the dimensions. */
  if (n != (long)PyArray_DIM(y_array, 0) || n != (long)PyArray_DIM(w_array, 0)) {
    PyErr_SetString(PyExc_RuntimeError, "Dimension mismatch between x, y, and w");
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    Py_DECREF(w_array);
    return NULL;
  }

  /* Build the output array */
  dims[0] = nx;
  dims[1] = ny;
  count_obj = PyArray_SimpleNew(2, dims, NPY_DOUBLE);
  if (count_obj == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't build output array");
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    Py_DECREF(w_array);
    Py_XDECREF(count_obj);
    return NULL;
  }

  count_array = (PyArrayObject *)count_obj;

  PyArray_FILLWBYTE(count_array, 0);

  if (n == 0) {
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    Py_DECREF(w_array);
    return count_obj;
  }

  arrays[0] = x_array;
  arrays[1] = y_array;
  arrays[2] = w_array;
  dtypes[0] = PyArray_DescrFromType(NPY_DOUBLE);
  dtypes[1] = PyArray_DescrFromType(NPY_DOUBLE);
  dtypes[2] = PyArray_DescrFromType(NPY_DOUBLE);
  iter = NpyIter_AdvancedNew(3, arrays,
                             NPY_ITER_EXTERNAL_LOOP | NPY_ITER_BUFFERED,
                             NPY_KEEPORDER, NPY_SAFE_CASTING, op_flags, dtypes,
                             -1, NULL, NULL, 0);
  Py_DECREF(dtypes[0]);
  Py_DECREF(dtypes[1]);
  Py_DECREF(dtypes[2]);
  if (iter == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    Py_DECREF(w_array);
    Py_DECREF(count_obj);
    return NULL;
  }

  /*
   * The iternext function gets stored in a local variable
   * so it can be called repeatedly in an efficient manner.
   */
  iternext = NpyIter_GetIterNext(iter, NULL);
  if (iternext == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
    NpyIter_Deallocate(iter);
    Py_DECREF(x_array);
    Py_DECREF(y_array);
    Py_DECREF(w_array);
    Py_DECREF(count_obj);
    return NULL;
  }

  /* The location of the data pointer which the iterator may update */
  dataptr = NpyIter_GetDataPtrArray(iter);

  /* The location of the stride which the iterator may update */
  strideptr = NpyIter_GetInnerStrideArray(iter);

  /* The location of the inner loop size which the iterator may update */
  innersizeptr = NpyIter_GetInnerLoopSizePtr(iter);

  /* Pre-compute variables for efficiency in the histogram calculation */
  fnx = nx;
  fny = ny;
  normx = fnx / (xmax - xmin);
  normy = fny / (ymax - ymin);

  /* Get C array for output array */
  count = (double *)PyArray_DATA(count_array);

  Py_BEGIN_ALLOW_THREADS

  do {

    /* Get the inner loop data/stride/count values */
    npy_intp stride0 = strideptr[0];
    npy_intp stride1 = strideptr[1];
    npy_intp stride2 = strideptr[2];
    npy_intp size = *innersizeptr;

    /* This is a typical inner loop for NPY_ITER_EXTERNAL_LOOP */
    while (size--) {

      tx = *(double *)dataptr[0];
      ty = *(double *)dataptr[1];
      tw = *(double *)dataptr[2];

      if (tx >= xmin && tx < xmax && ty >= ymin && ty < ymax) {
        ix = (tx - xmin) * normx;
        iy = (ty - ymin) * normy;
        if(ix == nx) ix -= 1;
        if(iy == ny) iy -= 1;
        count[iy + ny * ix] += tw;
      }

      dataptr[0] += stride0;
      dataptr[1] += stride1;
      dataptr[2] += stride2;
    }

  } while (iternext(iter));

  Py_END_ALLOW_THREADS

  NpyIter_Deallocate(iter);

  /* Clean up. */
  Py_DECREF(x_array);
  Py_DECREF(y_array);
  Py_DECREF(w_array);

  return count_obj;
}


/* The weighted and ndarray histogramdd entry points are
 * provided by the fast dd block above. */
