#!/usr/bin/env python3
"""Generates edge-case but spec-valid sparse MAT files (LE and BE) to exercise
matio's byte-swap and CSC validation paths. Run with -I."""
import struct
import sys
import zlib
import os

OUT = sys.argv[1]
os.makedirs(OUT, exist_ok=True)


def tag(dtype, nbytes, be):
    return struct.pack(">II" if be else "<II", dtype, nbytes)


def small_tag(dtype, payload, be):
    # small data element: upper 16 bits = length, lower 16 = type, then 4 bytes
    n = len(payload)
    word0 = (n << 16) | dtype
    return struct.pack(">I" if be else "<I", word0) + payload + b"\x00" * (4 - n)


def v5_sparse(path, be, compress, ir, jc, vals, nrows, ncols, dtype=9,
              logical=False, complex_im=None):
    # dtype: 9 double, 7 single, 3 int32 ...
    es = {9: 8, 7: 4, 3: 4, 2: 1, 4: 2}[dtype]
    body = b""
    flags = 5 | (0x0200 if logical else 0) | (0x0800 if complex_im is not None else 0)
    body += tag(6, 8, be) + struct.pack(">II" if be else "<II", flags, len(ir))
    dims = struct.pack(">ii" if be else "<ii", nrows, ncols)
    body += tag(5, 8, be) + dims
    body += small_tag(1, b"M", be)
    irb = b"".join(struct.pack(">I" if be else "<I", x) for x in ir)
    body += tag(6, len(irb), be) + irb
    if len(irb) % 8:
        body += b"\x00" * (8 - len(irb) % 8)
    jcb = b"".join(struct.pack(">I" if be else "<I", x) for x in jc)
    body += tag(6, len(jcb), be) + jcb
    if len(jcb) % 8:
        body += b"\x00" * (8 - len(jcb) % 8)

    def packvals(v):
        if dtype == 9:
            return b"".join(struct.pack(">d" if be else "<d", x) for x in v)
        if dtype == 7:
            return b"".join(struct.pack(">f" if be else "<f", x) for x in v)
        if dtype == 3:
            return b"".join(struct.pack(">i" if be else "<i", x) for x in v)
        if dtype == 2:
            return bytes(v)
        if dtype == 4:
            return b"".join(struct.pack(">H" if be else "<H", x) for x in v)

    rb = packvals(vals)
    body += tag(dtype, len(rb), be) + rb
    if len(rb) % 8:
        body += b"\x00" * (8 - len(rb) % 8)
    if complex_im is not None:
        ib = packvals(complex_im)
        body += tag(dtype, len(ib), be) + ib
        if len(ib) % 8:
            body += b"\x00" * (8 - len(ib) % 8)

    endian = b"IM" if not be else b"MI"
    text = b"MATLAB 5.0 MAT-file, platform"
    hdr = text + b" " * (116 - len(text)) + b"\x00" * 8
    hdr += struct.pack(("<H" if not be else ">H"), 0x0100) + endian
    assert len(hdr) == 128
    if compress:
        inner = tag(14, len(body), be) + body
        payload = zlib.compress(inner)
        out = hdr + tag(15, len(payload), be) + payload
    else:
        out = hdr + tag(14, len(body), be) + body
    open(path, "wb").write(out)


def v4_sparse(path, be, ir1, colidx1, vals, nrows_real, ncols_real,
              im=None, mopt_data=0):
    # v4 sparse: 3 (real) or 4 (complex) columns of doubles
    M = 1 if be else 0
    mopt = M * 1000 + mopt_data * 10 + 2
    nrows = len(ir1) + 1
    ncols = 4 if im is not None else 3
    hdr = struct.pack(">iiiii" if be else "<iiiii", mopt, nrows, ncols, 0, 2) + b"M\0"
    pre = ">" if be else "<"

    def dbl(x):
        return struct.pack(pre + "d", float(x))

    body = b"".join(dbl(x) for x in ir1) + dbl(nrows_real)
    body += b"".join(dbl(x) for x in colidx1) + dbl(ncols_real)
    body += b"".join(dbl(x) for x in vals) + dbl(0.0)
    if im is not None:
        body += b"".join(dbl(x) for x in im) + dbl(0.0)
    open(path, "wb").write(hdr + body)


# --- valid cases: 2x3 matrix, nnz with one unused ir slot (nzmax > nnz) ---
# rows/cols layout: entries (row0,col0),(row1,col0),(row0,col2); ir has an
# extra trailing slot to model nzmax larger than the referenced nnz.
ir = [0, 1, 0, 1]          # last slot unused
jc = [0, 2, 2, 3]
vals = [1.5, 2.5, 3.5, 9.0]
for be in (False, True):
    for comp in (False, True):
        v5_sparse(f"{OUT}/v5_{'be' if be else 'le'}_{'z' if comp else 'raw'}.mat",
                  be, comp, ir, jc, vals, 2, 3)
    v4_sparse(f"{OUT}/v4_{'be' if be else 'le'}.mat", be,
              [1, 2, 1, 2], [1, 1, 3, 0], vals, 2, 3)

# logical sparse
v5_sparse(f"{OUT}/v5_le_logical.mat", False, False, [0, 1], [0, 1, 2],
          [1, 1], 2, 2, dtype=9, logical=True)
# complex sparse
v5_sparse(f"{OUT}/v5_le_complex.mat", False, False, [0, 1], [0, 1, 2],
          [1.0, 2.0], 2, 2, complex_im=[3.0, 4.0])
# single and int16 (extended sparse types)
v5_sparse(f"{OUT}/v5_le_single.mat", False, False, [0], [0, 1, 1], [1.25], 2, 2, dtype=7)
v5_sparse(f"{OUT}/v5_le_uint16.mat", False, False, [0], [0, 1, 1], [7], 2, 2, dtype=4)
# empty (all-zero) sparse with many columns: jc all zero
big_ncols = 200000
v5_sparse(f"{OUT}/v5_le_empty_wide.mat", False, True, [], [0] * (big_ncols + 1),
          [], 5, big_ncols)
# v4 empty-ish: nir=0 means header mrows=1, one row index slot structurally
# (v4 always has >=1 row vector entry); build a genuinely zero matrix
v4_sparse(f"{OUT}/v4_le_basic.mat", False, [1], [1], [1.0], 1, 1)
print("generated", len(os.listdir(OUT)), "files")
