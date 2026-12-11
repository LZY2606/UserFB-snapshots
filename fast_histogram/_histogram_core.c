#define NPY_NO_DEPRECATED_API NPY_1_7_API_VERSION
#define Py_LIMITED_API 0x030a00f0

#include <Python.h>
#include <numpy/arrayobject.h>
#include <numpy/npy_math.h>
#include <stdlib.h>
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

/* Define the methods that will be available on the module. */
static PyMethodDef module_methods[] = {
    {"_histogram1d", _histogram1d, METH_VARARGS, _histogram1d_docstring},
    {"_histogram2d", _histogram2d, METH_VARARGS, _histogram2d_docstring},
    {"_histogramdd", _histogramdd, METH_VARARGS, _histogramdd_docstring},
    {"_histogram1d_weighted", _histogram1d_weighted, METH_VARARGS, _histogram1d_weighted_docstring},
    {"_histogram2d_weighted", _histogram2d_weighted, METH_VARARGS, _histogram2d_weighted_docstring},
    {"_histogramdd_weighted", _histogramdd_weighted, METH_VARARGS, _histogramdd_weighted_docstring},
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

/* =========================================================================
 * histogramdd
 *
 * The previous implementation routed every input through three buffered
 * NpyIter setups and several malloc/free pairs per call, which dominated
 * the cost for the small per-event arrays used by the trigger monitor.
 * The implementation below keeps the exact same binning arithmetic but:
 *
 *   * accepts the (N, D) sample array directly and describes its columns
 *     with pointer/stride/type triples instead of building column views;
 *   * accepts a plain Python integer for ``bins`` and plain nested
 *     sequences for ``range`` without materializing temporary arrays;
 *   * walks native numeric, aligned 1-D arrays with a direct strided loop
 *     (no iterator setup, no temporary copies), which also covers Fortran
 *     order, strided and reversed views;
 *   * falls back to the buffered NpyIter machinery for byte-swapped,
 *     multi-dimensional or otherwise awkward inputs;
 *   * treats NaN and +/-inf samples as out of range in every dimension,
 *     matching histogram1d/histogram2d.  The previous code computed a bin
 *     index from NaN (undefined behavior in C, potentially out of bounds).
 *
 * Everything needed for up to FH_MAX_STACK_DIM dimensions lives on the
 * stack, so the hot per-event path performs no malloc at all besides the
 * output histogram allocation itself.
 * ========================================================================= */

#define FH_MAX_STACK_DIM 8

/* Description of one histogram input coordinate (or the weights). */
typedef struct {
  char *ptr;
  npy_intp stride;
  int type;
  int eligible;
} fh_input;

/* Read one native numeric element and cast it to double.
 * Returns 1 on success, 0 if the type is not handled here. */
static int
fh_read_native(int type, const char *p, double *out)
{
  switch (type) {
  case NPY_FLOAT:
    *out = (double)(*(const float *)p);
    return 1;
  case NPY_DOUBLE:
    *out = *(const double *)p;
    return 1;
  case NPY_BOOL:
    *out = (double)(*(const npy_bool *)p);
    return 1;
  case NPY_BYTE:
    *out = (double)(*(const npy_byte *)p);
    return 1;
  case NPY_UBYTE:
    *out = (double)(*(const npy_ubyte *)p);
    return 1;
  case NPY_SHORT:
    *out = (double)(*(const npy_short *)p);
    return 1;
  case NPY_USHORT:
    *out = (double)(*(const npy_ushort *)p);
    return 1;
  case NPY_INT:
    *out = (double)(*(const npy_int *)p);
    return 1;
  case NPY_UINT:
    *out = (double)(*(const npy_uint *)p);
    return 1;
  case NPY_LONG:
    *out = (double)(*(const npy_long *)p);
    return 1;
  case NPY_ULONG:
    *out = (double)(*(const npy_ulong *)p);
    return 1;
  case NPY_LONGLONG:
    *out = (double)(*(const npy_longlong *)p);
    return 1;
  case NPY_ULONGLONG:
    *out = (double)(*(const npy_ulonglong *)p);
    return 1;
  default:
    return 0;
  }
}

/* Eligibility for the direct strided loop: a 1-D, aligned, native byte
 * order array of a plain numeric (or boolean) dtype. */
static int
fh_fast_eligible(PyArrayObject *a)
{
  int kind, type;

  if (PyArray_NDIM(a) != 1) {
    return 0;
  }
  if (!PyArray_ISNOTSWAPPED(a) || !PyArray_ISALIGNED(a)) {
    return 0;
  }
  kind = PyArray_DESCR(a)->kind;
  if (kind == 'i' || kind == 'u' || kind == 'b') {
    return 1;
  }
  if (kind == 'f') {
    type = PyArray_TYPE(a);
    /* Half precision falls back to the buffered iterator. */
    return type == NPY_FLOAT || type == NPY_DOUBLE;
  }
  return 0;
}

/* Whether a 2-D sample array's columns can be read directly. */
static int
fh_2d_fast_eligible(PyArrayObject *a)
{
  int kind, type;

  if (!PyArray_ISNOTSWAPPED(a) || !PyArray_ISALIGNED(a)) {
    return 0;
  }
  kind = PyArray_DESCR(a)->kind;
  if (kind == 'i' || kind == 'u' || kind == 'b') {
    return 1;
  }
  if (kind == 'f') {
    type = PyArray_TYPE(a);
    return type == NPY_FLOAT || type == NPY_DOUBLE;
  }
  return 0;
}

/* Given an owned array, return an owned 1-D view of it.  A 0-D scalar
 * array becomes a length-one view (matching np.atleast_1d); other arrays
 * are returned unchanged with an extra reference handed to the caller. */
static PyArrayObject *
fh_ensure_1d(PyArrayObject *a)
{
  if (PyArray_NDIM(a) >= 1) {
    Py_INCREF(a);
    return a;
  }
  {
    npy_intp col_dims[1] = {1};
    npy_intp col_strides[1] = {PyArray_ITEMSIZE(a)};
    PyObject *view;
    Py_INCREF(PyArray_DESCR(a));
    view = PyArray_NewFromDescr(&PyArray_Type, PyArray_DESCR(a),
                                1, col_dims, col_strides,
                                PyArray_BYTES(a), 0, NULL);
    if (view == NULL) {
      Py_DECREF(PyArray_DESCR(a));
      return NULL;
    }
    Py_INCREF(a);
    if (PyArray_SetBaseObject((PyArrayObject *)view, (PyObject *)a) < 0) {
      /* On failure SetBaseObject has already released the extra ref. */
      Py_DECREF(view);
      return NULL;
    }
    return (PyArrayObject *)view;
  }
}

/* Parse the ``bins`` argument into the per-dimension bin counts.
 * On success returns 0 and fills dims_out (length ndim); on failure an
 * exception is set and -1 is returned.  Any owned array reference is
 * returned through *bins_arr_out for later cleanup. */
static int
fh_parse_bins(PyObject *bins_obj, int ndim, npy_intp *dims_out,
              PyArrayObject **bins_arr_out)
{
  *bins_arr_out = NULL;

  if (PyIndex_Check(bins_obj) && !PyArray_Check(bins_obj)) {
    /* Plain Python (or other non-ndarray) integer scalar.  A 0-D ndarray
     * is deliberately excluded: the previous code raised TypeError on it,
     * and it is handled by the array branch below. */
    PyObject *idx = PyNumber_Index(bins_obj);
    long long b;
    if (idx == NULL) {
      return -1;
    }
    b = PyLong_AsLongLong(idx);
    Py_DECREF(idx);
    if (b == -1 && PyErr_Occurred()) {
      return -1;
    }
    for (int i = 0; i < ndim; i++) {
      dims_out[i] = (npy_intp)b;
    }
    for (int i = 0; i < ndim; i++) {
      if (dims_out[i] <= 0) {
        PyErr_SetString(PyExc_ValueError,
                        "all bin numbers should be strictly positive");
        return -1;
      }
    }
    return 0;
  }

  if (PyArray_Check(bins_obj)) {
    PyArrayObject *bins;
    if (PyArray_NDIM((PyArrayObject *)bins_obj) == 0) {
      /* Matches the previous len()-on-a-0-D-array TypeError. */
      PyErr_SetString(PyExc_TypeError, "len() of unsized object");
      return -1;
    }
    if (PyArray_NDIM((PyArrayObject *)bins_obj) == 1 &&
        PyArray_TYPE((PyArrayObject *)bins_obj) == NPY_INTP &&
        PyArray_ISNOTSWAPPED((PyArrayObject *)bins_obj) &&
        PyArray_ISALIGNED((PyArrayObject *)bins_obj)) {
      bins = (PyArrayObject *)bins_obj;
    } else {
      PyArray_Descr *dtype = PyArray_DescrFromType(NPY_INTP);
      bins = (PyArrayObject *)PyArray_FromAny(bins_obj, dtype, 1, 1,
                                              NPY_ARRAY_IN_ARRAY, NULL);
      Py_DECREF(dtype);
      if (bins == NULL) {
        return -1;
      }
      *bins_arr_out = bins;
    }
    if (PyArray_DIM(bins, 0) != ndim) {
      PyErr_SetString(PyExc_ValueError,
                      "number of bin counts does not match number of dimensions");
      return -1;
    }
    memcpy(dims_out, PyArray_DATA(bins), sizeof(npy_intp) * ndim);
    for (int i = 0; i < ndim; i++) {
      if (dims_out[i] <= 0) {
        PyErr_SetString(PyExc_ValueError,
                        "all bin numbers should be strictly positive");
        return -1;
      }
    }
    return 0;
  }

  {
    /* Sequence of bin counts, mirroring np.array(bins, dtype=np.intp):
     * integers are taken exactly, floats are truncated towards zero. */
    PyObject *fast = PySequence_Fast(bins_obj, "bins must be an integer or a sequence");
    Py_ssize_t len;
    if (fast == NULL) {
      return -1;
    }
    len = PySequence_Length(fast);
    if (len != ndim) {
      PyErr_SetString(PyExc_ValueError,
                      "number of bin counts does not match number of dimensions");
      Py_DECREF(fast);
      return -1;
    }
    for (Py_ssize_t i = 0; i < len; i++) {
      PyObject *item = PySequence_GetItem(fast, i);
      if (item == NULL) {
        Py_DECREF(fast);
        return -1;
      }
      if (PyIndex_Check(item)) {
        PyObject *idx = PyNumber_Index(item);
        long long v;
        Py_DECREF(item);
        if (idx == NULL) {
          Py_DECREF(fast);
          return -1;
        }
        v = PyLong_AsLongLong(idx);
        Py_DECREF(idx);
        if (v == -1 && PyErr_Occurred()) {
          Py_DECREF(fast);
          return -1;
        }
        dims_out[i] = (npy_intp)v;
      } else {
        double v = PyFloat_AsDouble(item);
        Py_DECREF(item);
        if (v == -1.0 && PyErr_Occurred()) {
          Py_DECREF(fast);
          return -1;
        }
        dims_out[i] = (npy_intp)v;
      }
    }
    for (Py_ssize_t i = 0; i < len; i++) {
      if (dims_out[i] <= 0) {
        PyErr_SetString(PyExc_ValueError,
                        "all bin numbers should be strictly positive");
        Py_DECREF(fast);
        return -1;
      }
    }
    Py_DECREF(fast);
    return 0;
  }
}

/* Parse the ``range`` argument into 2 * ndim contiguous doubles.
 * Writes either a borrowed pointer (when an ndarray was passed) or the
 * caller-provided stack buffer into *range_c_out.  Any owned array
 * reference is returned through *range_arr_out. */
static int
fh_parse_range(PyObject *range_obj, int ndim, double *stack_buf,
               double **range_c_out, PyArrayObject **range_arr_out)
{
  *range_arr_out = NULL;

  if (PyArray_Check(range_obj)) {
    PyArrayObject *range_arr = (PyArrayObject *)range_obj;
    if (PyArray_NDIM(range_arr) == 2 &&
        PyArray_DIM(range_arr, 0) == ndim &&
        PyArray_DIM(range_arr, 1) == 2 &&
        PyArray_TYPE(range_arr) == NPY_DOUBLE &&
        PyArray_ISNOTSWAPPED(range_arr) &&
        PyArray_ISALIGNED(range_arr) &&
        PyArray_ISCARRAY_RO(range_arr)) {
      *range_c_out = (double *)PyArray_DATA(range_arr);
      goto range_ok;
    }
    {
      PyArray_Descr *dtype = PyArray_DescrFromType(NPY_DOUBLE);
      PyArrayObject *copied = (PyArrayObject *)PyArray_FromAny(
        range_obj, dtype, 2, 2, NPY_ARRAY_IN_ARRAY, NULL);
      Py_DECREF(dtype);
      if (copied == NULL) {
        return -1;
      }
      if (PyArray_DIM(copied, 0) != ndim) {
        Py_DECREF(copied);
        PyErr_SetString(PyExc_ValueError,
                        "number of ranges does not equal number of dimensions");
        return -1;
      }
      if (PyArray_DIM(copied, 1) != 2) {
        Py_DECREF(copied);
        PyErr_SetString(PyExc_ValueError,
          "should pass a minimum and maximum value for each dimension");
        return -1;
      }
      *range_arr_out = copied;
      *range_c_out = (double *)PyArray_DATA(copied);
      goto range_ok;
    }
  }

  {
    PyObject *fast = PySequence_Fast(range_obj, "range must be a sequence of pairs");
    Py_ssize_t len;
    if (fast == NULL) {
      return -1;
    }
    len = PySequence_Length(fast);
    if (len != ndim) {
      Py_DECREF(fast);
      PyErr_SetString(PyExc_ValueError,
                      "number of ranges does not equal number of dimensions");
      return -1;
    }
    for (Py_ssize_t i = 0; i < len; i++) {
      PyObject *pair_obj = PySequence_GetItem(fast, i);
      PyObject *pair;
      PyObject *lo_obj, *hi_obj;
      double lo, hi;
      if (pair_obj == NULL) {
        Py_DECREF(fast);
        return -1;
      }
      pair = PySequence_Fast(pair_obj, "range must be a sequence of pairs");
      Py_DECREF(pair_obj);
      if (pair == NULL) {
        Py_DECREF(fast);
        return -1;
      }
      if (PySequence_Length(pair) != 2) {
        Py_DECREF(pair);
        Py_DECREF(fast);
        PyErr_SetString(PyExc_ValueError,
          "should pass a minimum and maximum value for each dimension");
        return -1;
      }
      lo_obj = PySequence_GetItem(pair, 0);
      hi_obj = PySequence_GetItem(pair, 1);
      Py_DECREF(pair);
      if (lo_obj == NULL || hi_obj == NULL) {
        Py_XDECREF(lo_obj);
        Py_XDECREF(hi_obj);
        Py_DECREF(fast);
        return -1;
      }
      lo = PyFloat_AsDouble(lo_obj);
      Py_DECREF(lo_obj);
      if (lo == -1.0 && PyErr_Occurred()) {
        Py_DECREF(hi_obj);
        Py_DECREF(fast);
        return -1;
      }
      hi = PyFloat_AsDouble(hi_obj);
      Py_DECREF(hi_obj);
      if (hi == -1.0 && PyErr_Occurred()) {
        Py_DECREF(fast);
        return -1;
      }
      stack_buf[2 * i] = lo;
      stack_buf[2 * i + 1] = hi;
    }
    Py_DECREF(fast);
    *range_c_out = stack_buf;
  }

range_ok:
  for (int j = 0; j < ndim; j++) {
    if ((*range_c_out)[2 * j] >= (*range_c_out)[2 * j + 1]) {
      Py_XDECREF(*range_arr_out);
      *range_arr_out = NULL;
      PyErr_SetString(PyExc_ValueError,
                      "each range should be strictly increasing");
      return -1;
    }
  }
  return 0;
}

/* Specialized unweighted inner loops: the binning arithmetic is done in
 * double in exactly the same order as the buffered-iterator version. */
static void
fh_count_f32(long n, int ndim, const fh_input *in,
             const double *range_c, const double *norms,
             const npy_intp *dims, const npy_intp *idx_strides,
             double *count)
{
  for (long k = 0; k < n; k++) {
    npy_intp bin_idx = 0;
    int in_range = 1;
    for (int j = 0; j < ndim; j++) {
      double tx = (double)(*(const float *)(in[j].ptr + k * in[j].stride));
      if (!npy_isfinite(tx) ||
          tx < range_c[2 * j] || tx >= range_c[2 * j + 1]) {
        in_range = 0;
        break;
      }
      npy_intp local = (npy_intp)((tx - range_c[2 * j]) * norms[j]);
      if (local == dims[j]) {
        local -= 1;
      }
      bin_idx += idx_strides[j] * local;
    }
    if (in_range) {
      count[bin_idx] += 1.0;
    }
  }
}

static void
fh_count_f64(long n, int ndim, const fh_input *in,
             const double *range_c, const double *norms,
             const npy_intp *dims, const npy_intp *idx_strides,
             double *count)
{
  for (long k = 0; k < n; k++) {
    npy_intp bin_idx = 0;
    int in_range = 1;
    for (int j = 0; j < ndim; j++) {
      double tx = *(const double *)(in[j].ptr + k * in[j].stride);
      if (!npy_isfinite(tx) ||
          tx < range_c[2 * j] || tx >= range_c[2 * j + 1]) {
        in_range = 0;
        break;
      }
      npy_intp local = (npy_intp)((tx - range_c[2 * j]) * norms[j]);
      if (local == dims[j]) {
        local -= 1;
      }
      bin_idx += idx_strides[j] * local;
    }
    if (in_range) {
      count[bin_idx] += 1.0;
    }
  }
}

static void
fh_count_generic(long n, int ndim, const fh_input *in,
                 const double *range_c, const double *norms,
                 const npy_intp *dims, const npy_intp *idx_strides,
                 double *count)
{
  for (long k = 0; k < n; k++) {
    npy_intp bin_idx = 0;
    int in_range = 1;
    for (int j = 0; j < ndim; j++) {
      double tx;
      fh_read_native(in[j].type, in[j].ptr + k * in[j].stride, &tx);
      if (!npy_isfinite(tx) ||
          tx < range_c[2 * j] || tx >= range_c[2 * j + 1]) {
        in_range = 0;
        break;
      }
      npy_intp local = (npy_intp)((tx - range_c[2 * j]) * norms[j]);
      if (local == dims[j]) {
        local -= 1;
      }
      bin_idx += idx_strides[j] * local;
    }
    if (in_range) {
      count[bin_idx] += 1.0;
    }
  }
}

static void
fh_count_weighted_f64(long n, int ndim, const fh_input *in,
                      const fh_input *w,
                      const double *range_c, const double *norms,
                      const npy_intp *dims, const npy_intp *idx_strides,
                      double *count)
{
  for (long k = 0; k < n; k++) {
    npy_intp bin_idx = 0;
    int in_range = 1;
    for (int j = 0; j < ndim; j++) {
      double tx = *(const double *)(in[j].ptr + k * in[j].stride);
      if (!npy_isfinite(tx) ||
          tx < range_c[2 * j] || tx >= range_c[2 * j + 1]) {
        in_range = 0;
        break;
      }
      npy_intp local = (npy_intp)((tx - range_c[2 * j]) * norms[j]);
      if (local == dims[j]) {
        local -= 1;
      }
      bin_idx += idx_strides[j] * local;
    }
    double tw = *(const double *)(w->ptr + k * w->stride);
    if (in_range) {
      count[bin_idx] += tw;
    }
  }
}

static void
fh_count_weighted_generic(long n, int ndim, const fh_input *in,
                          const fh_input *w,
                          const double *range_c, const double *norms,
                          const npy_intp *dims, const npy_intp *idx_strides,
                          double *count)
{
  for (long k = 0; k < n; k++) {
    npy_intp bin_idx = 0;
    int in_range = 1;
    for (int j = 0; j < ndim; j++) {
      double tx;
      fh_read_native(in[j].type, in[j].ptr + k * in[j].stride, &tx);
      if (!npy_isfinite(tx) ||
          tx < range_c[2 * j] || tx >= range_c[2 * j + 1]) {
        in_range = 0;
        break;
      }
      npy_intp local = (npy_intp)((tx - range_c[2 * j]) * norms[j]);
      if (local == dims[j]) {
        local -= 1;
      }
      bin_idx += idx_strides[j] * local;
    }
    double tw;
    fh_read_native(w->type, w->ptr + k * w->stride, &tw);
    if (in_range) {
      count[bin_idx] += tw;
    }
  }
}

/* Shared implementation for the weighted and unweighted dd histograms. */
static PyObject *
histogramdd_impl(PyObject *sample_obj, PyObject *bins_obj, PyObject *range_obj,
                 PyObject *weights_obj)
{
  const int have_weights = (weights_obj != NULL);
  int ndim;
  /* Small-dimensionality cases (the per-event hot path, D <= 8) use these
   * stack buffers directly and perform no malloc besides the output array.
   * Larger D transparently switches to heap-allocated mirrors, preserving
   * the arbitrary-dimensionality support of the previous implementation. */
  npy_intp dims_s[FH_MAX_STACK_DIM];
  npy_intp idx_s[FH_MAX_STACK_DIM];
  double norms_s[FH_MAX_STACK_DIM];
  double range_s[2 * FH_MAX_STACK_DIM];
  fh_input in_s[FH_MAX_STACK_DIM];
  PyArrayObject *refs_s[FH_MAX_STACK_DIM];
  npy_intp *dims_p = dims_s;
  npy_intp *idx_p = idx_s;
  double *norms_p = norms_s;
  /* range_buf is the scratch space for sequence-form ranges; range_c ends
   * up pointing either at it or directly at ndarray data. */
  double *range_buf = range_s;
  double *range_c = range_s;
  fh_input *in_p = in_s;
  PyArrayObject **refs = refs_s;
  int heap_used = 0;

  PyArrayObject *sample_keep = NULL;
  PyArrayObject *weights_array = NULL;
  PyArrayObject *range_keep = NULL;
  PyArrayObject *bins_keep = NULL;
  PyArrayObject *count_array;
  PyObject *count_obj;
  long n;
  double *count;
  int use_fast_path;
  int sample_is_2d = 0;
  int n_refs = 0;

  for (int i = 0; i < FH_MAX_STACK_DIM; i++) {
    refs_s[i] = NULL;
  }

  /* ------------------------- parse the sample ------------------------- */
  if (PyTuple_Check(sample_obj)) {

    ndim = (int)PyTuple_Size(sample_obj);
    if (ndim < 0) {
      return NULL;
    }
    if (ndim > FH_MAX_STACK_DIM) {
      /* Switch every per-dimension buffer onto the heap. */
      refs = (PyArrayObject **)calloc((size_t)ndim, sizeof(PyArrayObject *));
      in_p = (fh_input *)calloc((size_t)ndim, sizeof(fh_input));
      dims_p = (npy_intp *)malloc(sizeof(npy_intp) * ndim);
      idx_p = (npy_intp *)malloc(sizeof(npy_intp) * ndim);
      norms_p = (double *)malloc(sizeof(double) * ndim);
      range_buf = (double *)malloc(sizeof(double) * 2 * ndim);
      if (refs == NULL || in_p == NULL || dims_p == NULL || idx_p == NULL ||
          norms_p == NULL || range_buf == NULL) {
        free(refs); free(in_p); free(dims_p); free(idx_p);
        free(norms_p); free(range_buf);
        return PyErr_NoMemory();
      }
      range_c = range_buf;
      heap_used = 1;
    }
    for (int i = 0; i < ndim; i++) {
      PyArrayObject *a =
        (PyArrayObject *)PyArray_FROM_O(PyTuple_GetItem(sample_obj, i));
      if (a == NULL) {
        n_refs = i;
        goto fail_refs;
      }
      refs[i] = fh_ensure_1d(a);
      Py_DECREF(a);
      if (refs[i] == NULL) {
        n_refs = i;
        goto fail_refs;
      }
    }
    n_refs = ndim;

  } else {

    PyArrayObject *sample = (PyArrayObject *)PyArray_FROM_O(sample_obj);
    if (sample == NULL) {
      PyErr_SetString(PyExc_TypeError, "Couldn't parse at least one of the input arrays."
        " `range` must be passed as a 2D ndarray of type `np.double`,"
        " `bins` must be passed as a 1D ndarray of type `np.intp`.");
      return NULL;
    }

    if (PyArray_NDIM(sample) <= 1) {
      ndim = 1;
      /* Match np.atleast_2d: treat a 0-D scalar array as one sample. */
      refs[0] = fh_ensure_1d(sample);
      Py_DECREF(sample);
      if (refs[0] == NULL) {
        return NULL;
      }
      n_refs = 1;
    } else if (PyArray_NDIM(sample) == 2) {
      ndim = (int)PyArray_DIM(sample, 1);
      if (ndim > FH_MAX_STACK_DIM) {
        refs = (PyArrayObject **)calloc((size_t)ndim, sizeof(PyArrayObject *));
        in_p = (fh_input *)calloc((size_t)ndim, sizeof(fh_input));
        dims_p = (npy_intp *)malloc(sizeof(npy_intp) * ndim);
        idx_p = (npy_intp *)malloc(sizeof(npy_intp) * ndim);
        norms_p = (double *)malloc(sizeof(double) * ndim);
        range_buf = (double *)malloc(sizeof(double) * 2 * ndim);
        if (refs == NULL || in_p == NULL || dims_p == NULL || idx_p == NULL ||
            norms_p == NULL || range_buf == NULL) {
          free(refs); free(in_p); free(dims_p); free(idx_p);
          free(norms_p); free(range_buf);
          Py_DECREF(sample);
          return PyErr_NoMemory();
        }
        range_c = range_buf;
        heap_used = 1;
      }
      sample_keep = sample;
      sample_is_2d = 1;
    } else {
      Py_DECREF(sample);
      PyErr_SetString(PyExc_TypeError, "sample must be a 1D or 2D array");
      return NULL;
    }
  }

  if (have_weights) {
    weights_array = (PyArrayObject *)PyArray_FROM_O(weights_obj);
    if (weights_array == NULL) {
      PyErr_SetString(PyExc_TypeError, "Couldn't parse at least one of the input arrays."
        " `range` must be passed as a 2D ndarray of type `np.double`,"
        " `bins` must be passed as a 1D ndarray of type `np.intp`.");
      goto fail_refs;
    }
  }

  /* ---------------------- describe input columns ---------------------- */
  if (sample_is_2d) {
    /* No view objects: describe the columns of the (N, D) array directly. */
    int eligible = fh_2d_fast_eligible(sample_keep);
    n = (long)PyArray_DIM(sample_keep, 0);
    for (int j = 0; j < ndim; j++) {
      in_p[j].ptr = PyArray_BYTES(sample_keep) + j * PyArray_STRIDE(sample_keep, 1);
      in_p[j].stride = PyArray_STRIDE(sample_keep, 0);
      in_p[j].type = PyArray_TYPE(sample_keep);
      in_p[j].eligible = eligible;
    }
  } else {
    n = (long)PyArray_DIM(refs[0], 0);
    for (int j = 0; j < ndim; j++) {
      in_p[j].ptr = PyArray_BYTES(refs[j]);
      in_p[j].stride = PyArray_STRIDE(refs[j], 0);
      in_p[j].type = PyArray_TYPE(refs[j]);
      in_p[j].eligible = fh_fast_eligible(refs[j]);
    }
  }

  /* ----------------------- bins, then ranges ------------------------- */
  /* Validation order matches the previous implementation: bin/range
   * ValueErrors are raised before sample-length RuntimeErrors. */
  if (fh_parse_bins(bins_obj, ndim, dims_p, &bins_keep) < 0) {
    goto fail_refs;
  }
  if (fh_parse_range(range_obj, ndim, range_buf, &range_c, &range_keep) < 0) {
    goto fail_refs;
  }

  /* ------------------------------ weights ----------------------------- */
  if (have_weights) {
    if ((long)PyArray_DIM(weights_array, 0) != n) {
      PyErr_SetString(PyExc_RuntimeError,
                      "Lengths of sample and/or weight arrays do not match.");
      goto fail_refs;
    }
  }
  if (!sample_is_2d && (ndim > 1 || have_weights)) {
    for (int i = 0; i < ndim; i++) {
      if ((long)PyArray_DIM(refs[i], 0) != n) {
        PyErr_SetString(PyExc_RuntimeError, "Lengths of sample arrays do not match.");
        goto fail_refs;
      }
    }
  }

  /* build the output array */
  count_obj = PyArray_SimpleNew(ndim, dims_p, NPY_DOUBLE);
  if (count_obj == NULL) {
    PyErr_SetString(PyExc_RuntimeError, "Couldn't build output array");
    goto fail_refs;
  }
  count_array = (PyArrayObject *)count_obj;
  PyArray_FILLWBYTE(count_array, 0);

  if (n == 0) {
    goto done;
  }

  /* pre-compute the bin normalizations for all dimensions */
  for (int j = 0; j < ndim; j++) {
    norms_p[j] = (double)dims_p[j] / (range_c[2 * j + 1] - range_c[2 * j]);
  }

  /* Pre-compute index strides:
   * 1D: bin_idx = ix                              -> {1}
   * 2D: bin_idx = ny * ix + iy                    -> {ny, 1}
   * 3D: bin_idx = nz * ny * ix + nz * iy + iz     -> {nz*ny, nz, 1}
   */
  for (int i = 0; i < ndim; i++) {
    idx_p[i] = 1;
  }
  if (ndim > 1) {
    for (int i = ndim - 1; i > 0; i--) {
      idx_p[i - 1] = idx_p[i] * dims_p[i];
    }
  }

  count = (double *)PyArray_DATA(count_array);

  /* Can every input be handled by the direct strided loop? */
  use_fast_path = 1;
  for (int i = 0; i < ndim; i++) {
    if (!in_p[i].eligible) {
      use_fast_path = 0;
      break;
    }
  }
  if (have_weights && !fh_fast_eligible(weights_array)) {
    use_fast_path = 0;
  }

  if (use_fast_path) {

    int all_f32 = 1, all_f64 = 1;
    for (int j = 0; j < ndim; j++) {
      if (in_p[j].type != NPY_FLOAT) {
        all_f32 = 0;
      }
      if (in_p[j].type != NPY_DOUBLE) {
        all_f64 = 0;
      }
    }

    Py_BEGIN_ALLOW_THREADS

    if (have_weights) {
      fh_input win;
      win.ptr = PyArray_BYTES(weights_array);
      win.stride = PyArray_STRIDE(weights_array, 0);
      win.type = PyArray_TYPE(weights_array);
      if (all_f64 && win.type == NPY_DOUBLE) {
        fh_count_weighted_f64(n, ndim, in_p, &win, range_c, norms_p,
                              dims_p, idx_p, count);
      } else {
        fh_count_weighted_generic(n, ndim, in_p, &win, range_c, norms_p,
                                  dims_p, idx_p, count);
      }
    } else if (all_f32) {
      fh_count_f32(n, ndim, in_p, range_c, norms_p, dims_p, idx_p, count);
    } else if (all_f64) {
      fh_count_f64(n, ndim, in_p, range_c, norms_p, dims_p, idx_p, count);
    } else {
      fh_count_generic(n, ndim, in_p, range_c, norms_p, dims_p, idx_p, count);
    }

    Py_END_ALLOW_THREADS

  } else {

    /* Fallback for byte-swapped, multi-dimensional or otherwise awkward
     * inputs: the buffered iterator casts everything to double, exactly
     * like the previous implementation. */
    int n_inputs = ndim + (have_weights ? 1 : 0);
    PyArrayObject **iter_arrays;
    PyArray_Descr **dtypes;
    npy_uint32 *op_flags;
    NpyIter *iter;
    NpyIter_IterNextFunc *iternext;
    char **dataptr;
    npy_intp *strideptr, *innersizeptr;

    iter_arrays = (PyArrayObject **)malloc(sizeof(PyArrayObject *) * n_inputs);
    dtypes = (PyArray_Descr **)malloc(sizeof(PyArray_Descr *) * n_inputs);
    op_flags = (npy_uint32 *)malloc(sizeof(npy_uint32) * n_inputs);
    if (iter_arrays == NULL || dtypes == NULL || op_flags == NULL) {
      free(iter_arrays);
      free(dtypes);
      free(op_flags);
      return PyErr_NoMemory();
    }

    if (sample_is_2d) {
      /* Lazily build the 1-D column views the iterator expects. */
      for (int j = 0; j < ndim; j++) {
        npy_intp col_dims[1] = {PyArray_DIM(sample_keep, 0)};
        npy_intp col_strides[1] = {PyArray_STRIDE(sample_keep, 0)};
        char *col_data =
          PyArray_BYTES(sample_keep) + j * PyArray_STRIDE(sample_keep, 1);
        PyObject *view;
        Py_INCREF(PyArray_DESCR(sample_keep));
        view = PyArray_NewFromDescr(&PyArray_Type, PyArray_DESCR(sample_keep),
                                    1, col_dims, col_strides,
                                    col_data, 0, NULL);
        if (view == NULL) {
          Py_DECREF(PyArray_DESCR(sample_keep));
          free(iter_arrays);
          free(dtypes);
          free(op_flags);
          goto fail_refs;
        }
        Py_INCREF(sample_keep);
        if (PyArray_SetBaseObject((PyArrayObject *)view,
                                  (PyObject *)sample_keep) < 0) {
          /* On failure SetBaseObject has already released the extra ref. */
          Py_DECREF(view);
          free(iter_arrays);
          free(dtypes);
          free(op_flags);
          goto fail_refs;
        }
        iter_arrays[j] = (PyArrayObject *)view;
      }
    } else {
      for (int j = 0; j < ndim; j++) {
        iter_arrays[j] = refs[j];
      }
    }
    if (have_weights) {
      iter_arrays[ndim] = weights_array;
    }

    for (int i = 0; i < n_inputs; i++) {
      dtypes[i] = PyArray_DescrFromType(NPY_DOUBLE);
      op_flags[i] = NPY_ITER_READONLY;
    }
    iter = NpyIter_AdvancedNew(n_inputs, iter_arrays,
                               NPY_ITER_EXTERNAL_LOOP | NPY_ITER_BUFFERED,
                               NPY_KEEPORDER, NPY_SAFE_CASTING, op_flags,
                               dtypes, -1, NULL, NULL, 0);
    for (int i = 0; i < n_inputs; i++) {
      Py_DECREF(dtypes[i]);
    }
    if (sample_is_2d) {
      for (int j = 0; j < ndim; j++) {
        Py_DECREF(iter_arrays[j]);
      }
    }
    free(iter_arrays);
    free(dtypes);
    free(op_flags);
    if (iter == NULL) {
      PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
      goto fail_refs;
    }

    iternext = NpyIter_GetIterNext(iter, NULL);
    if (iternext == NULL) {
      PyErr_SetString(PyExc_RuntimeError, "Couldn't set up iterator");
      NpyIter_Deallocate(iter);
      goto fail_refs;
    }
    dataptr = NpyIter_GetDataPtrArray(iter);
    strideptr = NpyIter_GetInnerStrideArray(iter);
    innersizeptr = NpyIter_GetInnerLoopSizePtr(iter);

    Py_BEGIN_ALLOW_THREADS

    do {
      npy_intp size = *innersizeptr;
      while (size--) {
        npy_intp bin_idx = 0;
        int in_range = 1;
        for (int i = 0; i < ndim; i++) {
          double tx = *(double *)dataptr[i];
          dataptr[i] += strideptr[i];
          if (!npy_isfinite(tx) ||
              tx < range_c[2 * i] || tx >= range_c[2 * i + 1]) {
            in_range = 0;
          } else {
            npy_intp local = (npy_intp)((tx - range_c[2 * i]) * norms_p[i]);
            if (local == dims_p[i]) {
              local -= 1;
            }
            bin_idx += idx_p[i] * local;
          }
        }
        if (have_weights) {
          double tw = *(double *)dataptr[ndim];
          dataptr[ndim] += strideptr[ndim];
          if (in_range) {
            count[bin_idx] += tw;
          }
        } else if (in_range) {
          count[bin_idx] += 1.0;
        }
      }
    } while (iternext(iter));

    Py_END_ALLOW_THREADS

    NpyIter_Deallocate(iter);
  }

done:
  for (int i = 0; i < n_refs; i++) {
    Py_XDECREF(refs[i]);
  }
  Py_XDECREF(sample_keep);
  Py_XDECREF(weights_array);
  Py_XDECREF(range_keep);
  Py_XDECREF(bins_keep);
  if (heap_used) {
    free(refs);
    free(in_p);
    free(dims_p);
    free(idx_p);
    free(norms_p);
    free(range_buf);
  }
  return count_obj;

fail_refs:
  for (int i = 0; i < n_refs; i++) {
    Py_XDECREF(refs[i]);
  }
  Py_XDECREF(sample_keep);
  Py_XDECREF(weights_array);
  Py_XDECREF(range_keep);
  Py_XDECREF(bins_keep);
  if (heap_used) {
    free(refs);
    free(in_p);
    free(dims_p);
    free(idx_p);
    free(norms_p);
    free(range_buf);
  }
  return NULL;
}

static PyObject *_histogramdd(PyObject *self, PyObject *args) {

  PyObject *sample_obj, *range_obj, *bins_obj;

  /* Parse the input tuple */
  if (!PyArg_ParseTuple(args, "OOO", &sample_obj, &bins_obj, &range_obj)) {
    PyErr_SetString(PyExc_TypeError, "Error parsing input");
    return NULL;
  }

  return histogramdd_impl(sample_obj, bins_obj, range_obj, NULL);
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
    Py_DECREF(w_array);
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

static PyObject *_histogramdd_weighted(PyObject *self, PyObject *args) {

  PyObject *sample_obj, *range_obj, *bins_obj, *weights_obj;

  /* Parse the input tuple */
  if (!PyArg_ParseTuple(args, "OOOO", &sample_obj, &bins_obj, &range_obj,
                        &weights_obj)) {
    PyErr_SetString(PyExc_TypeError, "Error parsing input");
    return NULL;
  }

  return histogramdd_impl(sample_obj, bins_obj, range_obj, weights_obj);
}
