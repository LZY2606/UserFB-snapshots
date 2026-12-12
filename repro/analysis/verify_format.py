"""Verify the cache file format and grid layout are unchanged between old and new caches."""
import glob
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def header(path):
    with open(path, "rb") as fh:
        data = fh.read(8 * 6 + 4 * 3 + 8 * 3 + 8 * 3 + 8 + 8)
    off = 0
    box = struct.unpack_from("<6d", data, off); off += 48
    res = struct.unpack_from("<3I", data, off); off += 12
    cell = struct.unpack_from("<3d", data, off); off += 24
    inv = struct.unpack_from("<3d", data, off); off += 24
    n_cells = struct.unpack_from("<Q", data, off)[0]; off += 8
    n_fields = struct.unpack_from("<Q", data, off)[0]
    return box, res, cell, inv, n_cells, n_fields, os.path.getsize(path)


old = glob.glob(os.path.join(HERE, "run_baseline", "Cache", "*.cdm"))[0]
new = glob.glob(os.path.join(HERE, sys.argv[1], "Cache", "*.cdm"))[0]
ho, hn = header(old), header(new)
names = ("domain box", "resolution", "cell_size", "inv_cell_size", "n_cells", "n_fields", "file bytes")
print("%-12s %-45s %-45s" % ("field", "old", "new"))
for name, a, b in zip(names, ho, hn):
    if isinstance(a, tuple):
        a = tuple(round(v, 6) for v in a)
        b = tuple(round(v, 6) for v in b)
    print("%-12s %-45s %-45s %s" % (name, a, b, "SAME" if a == b else "DIFF"))
