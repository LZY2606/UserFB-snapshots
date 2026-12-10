"""ctypes binding for the semi-sorted cuckoo filter used by the event deduper.

Build the shared library first with ``make pylib`` from the repository root.
"""

import ctypes
import os
import sys

import numpy as np

_HERE = os.path.dirname(os.path.abspath(__file__))
_LIBNAME = "libcfshim.dylib" if sys.platform == "darwin" else "libcfshim.so"
_MASK64 = 0xFFFFFFFFFFFFFFFF


class FilterFull(RuntimeError):
    pass


def _load():
    lib = ctypes.CDLL(os.path.join(_HERE, _LIBNAME))
    vp, u64, sz = ctypes.c_void_p, ctypes.c_uint64, ctypes.c_size_t
    u64p = ctypes.POINTER(ctypes.c_uint64)
    u8p = ctypes.POINTER(ctypes.c_uint8)
    lib.cf_new.argtypes, lib.cf_new.restype = [u64, u64], vp
    lib.cf_free.argtypes, lib.cf_free.restype = [vp], None
    lib.cf_add.argtypes, lib.cf_add.restype = [vp, u64], ctypes.c_int
    lib.cf_contains.argtypes, lib.cf_contains.restype = [vp, u64], ctypes.c_int
    lib.cf_check_and_add.argtypes = [vp, u64p, sz, u8p]
    lib.cf_check_and_add.restype = sz
    lib.cf_contains_many.argtypes = [vp, u64p, sz, u8p]
    lib.cf_contains_many.restype = None
    lib.cf_size.argtypes, lib.cf_size.restype = [vp], u64
    lib.cf_bytes.argtypes, lib.cf_bytes.restype = [vp], u64
    return lib


_lib = _load()


def _as_u64(keys):
    """Return a contiguous uint64 array with the same per-key value as
    ``int(key) & 0xFFFFFFFFFFFFFFFF``.

    The common cases (uint64/int64 numpy arrays, contiguous or not, and lists
    of Python ints) are converted without a per-element Python loop.
    """
    arr = np.asarray(keys)
    kind = arr.dtype.kind
    if kind == "u":
        if arr.dtype != np.uint64:
            arr = arr.astype(np.uint64)
        return np.ascontiguousarray(arr)
    if kind == "i":
        if arr.dtype != np.int64:
            arr = arr.astype(np.int64)
        # Bit pattern is the two's-complement representation, which is exactly
        # what masking a negative Python int produces.
        return np.ascontiguousarray(arr).view(np.uint64)
    # Object arrays (e.g. Python ints outside the int64/uint64 range) and any
    # other scalar type need the exact int()-and-mask semantics.
    arr = np.asarray(arr).reshape(-1)
    return np.fromiter(
        (int(k) & _MASK64 for k in arr), dtype=np.uint64, count=arr.size)


def _out_buffer(n):
    """Uninitialised byte array plus a bool view sharing its memory."""
    raw = np.empty(n, dtype=np.uint8)
    return raw, raw.view(np.bool_)


class CuckooFilter:
    """Approximate set of 64-bit ids. Same capacity + seed => same answers."""

    def __init__(self, capacity, seed=0):
        self._h = _lib.cf_new(int(capacity), int(seed))
        if not self._h:
            raise MemoryError("cf_new failed")

    def close(self):
        if self._h:
            _lib.cf_free(self._h)
            self._h = None

    def __del__(self):
        self.close()

    def __len__(self):
        return int(_lib.cf_size(self._h))

    @property
    def nbytes(self):
        return int(_lib.cf_bytes(self._h))

    def add(self, key):
        if _lib.cf_add(self._h, int(key)) != 0:
            raise FilterFull("filter is full")

    def __contains__(self, key):
        return bool(_lib.cf_contains(self._h, int(key)))

    def check_and_add(self, keys):
        """Return a bool array: True where the id was already reported by the
        filter, False where it was new (and has now been inserted)."""
        vals = _as_u64(keys)
        n = vals.size
        raw, out = _out_buffer(n)
        rejected = _lib.cf_check_and_add(
            self._h,
            vals.ctypes.data_as(ctypes.POINTER(ctypes.c_uint64)),
            n,
            raw.ctypes.data_as(ctypes.POINTER(ctypes.c_uint8)),
        )
        if rejected:
            raise FilterFull("%d ids rejected: filter is full" % rejected)
        return out

    def contains_many(self, keys):
        """Return a bool array with the membership answer for every id."""
        vals = _as_u64(keys)
        n = vals.size
        raw, out = _out_buffer(n)
        _lib.cf_contains_many(
            self._h,
            vals.ctypes.data_as(ctypes.POINTER(ctypes.c_uint64)),
            n,
            raw.ctypes.data_as(ctypes.POINTER(ctypes.c_uint8)),
        )
        return out
