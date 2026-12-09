"""ctypes binding for the semi-sorted cuckoo filter used by the event deduper.

Build the shared library first with ``make pylib`` from the repository root.
"""

import ctypes
import os
import sys

import numpy as np

_HERE = os.path.dirname(os.path.abspath(__file__))
_LIBNAME = "libcfshim.dylib" if sys.platform == "darwin" else "libcfshim.so"
_CHUNK = 4096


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


def _chunks(keys):
    for start in range(0, len(keys), _CHUNK):
        yield keys[start:start + _CHUNK]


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
        keys = np.asarray(keys)
        out = []
        rejected = 0
        for chunk in _chunks(keys):
            vals = [int(k) & 0xFFFFFFFFFFFFFFFF for k in chunk]
            buf = (ctypes.c_uint64 * len(vals))(*vals)
            res = (ctypes.c_uint8 * len(vals))()
            rejected += _lib.cf_check_and_add(self._h, buf, len(vals), res)
            out.extend(bool(r) for r in res)
        if rejected:
            raise FilterFull("%d ids rejected: filter is full" % rejected)
        return np.array(out, dtype=bool)

    def contains_many(self, keys):
        """Return a bool array with the membership answer for every id."""
        keys = np.asarray(keys)
        out = []
        for chunk in _chunks(keys):
            vals = [int(k) & 0xFFFFFFFFFFFFFFFF for k in chunk]
            buf = (ctypes.c_uint64 * len(vals))(*vals)
            res = (ctypes.c_uint8 * len(vals))()
            _lib.cf_contains_many(self._h, buf, len(vals), res)
            out.extend(bool(r) for r in res)
        return np.array(out, dtype=bool)
