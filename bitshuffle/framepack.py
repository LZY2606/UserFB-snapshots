"""
Frame packs: many equally shaped frames in one self-describing buffer.

Every frame is stored as an independent bitshuffle/LZ4 chunk using the same
chunk layout as the HDF5 filter (8-byte big-endian uncompressed size, 4-byte
big-endian block size in bytes, then the compressed blocks).  A table of
offsets follows the pack header, so any single frame can be decoded without
touching the others.

Pack layout (all integers big-endian)::

    magic      4 bytes   b"BSFP"
    version    uint8     1
    dtype_len  uint8
    dtype      dtype_len bytes, ``numpy.dtype.str`` in ASCII
    ndim       uint8     number of dimensions of one frame
    shape      ndim * uint32
    nframes    uint64
    block_size uint32    in elements
    offsets    (nframes + 1) * uint64, relative to the end of the table
    chunks     nframes chunks, back to back

"""

from __future__ import absolute_import, division, print_function

import struct

import numpy as np

from bitshuffle import ext

__all__ = ["pack_frames", "unpack_frames", "read_frame", "frame_info"]

MAGIC = b"BSFP"
VERSION = 1

_BLOCKED_MULT = 8
_TARGET_BLOCK_SIZE_B = 8192
_MIN_RECOMMEND_BLOCK = 128


def _default_block_size(itemsize):
    # Must match bshuf_default_block_size() in the C library.
    block_size = _TARGET_BLOCK_SIZE_B // itemsize
    block_size = (block_size // _BLOCKED_MULT) * _BLOCKED_MULT
    return max(block_size, _MIN_RECOMMEND_BLOCK)


def _encode_header(dtype, frame_shape, nframes, block_size):
    dstr = dtype.str.encode("ascii")
    parts = [
        MAGIC,
        struct.pack(">BB", VERSION, len(dstr)),
        dstr,
        struct.pack(">B", len(frame_shape)),
        struct.pack(">%dI" % len(frame_shape), *frame_shape),
        struct.pack(">QI", nframes, block_size),
    ]
    return b"".join(parts)


def frame_info(buf):
    """Parse a pack header.

    Returns a dict with ``dtype``, ``shape`` (of one frame), ``nframes``,
    ``block_size``, ``offsets`` (numpy uint64 array of length nframes + 1)
    and ``data_start``.
    """
    mv = memoryview(buf)
    if len(mv) < 6 or bytes(mv[:4]) != MAGIC:
        raise ValueError("Not a frame pack.")
    version, dlen = struct.unpack_from(">BB", mv, 4)
    if version != VERSION:
        raise ValueError("Unsupported frame pack version %d." % version)
    pos = 6
    dtype = np.dtype(bytes(mv[pos : pos + dlen]).decode("ascii"))
    pos += dlen
    (ndim,) = struct.unpack_from(">B", mv, pos)
    pos += 1
    shape = struct.unpack_from(">%dI" % ndim, mv, pos)
    pos += 4 * ndim
    nframes, block_size = struct.unpack_from(">QI", mv, pos)
    pos += 12
    table_end = pos + 8 * (nframes + 1)
    if table_end > len(mv):
        raise ValueError("Truncated frame pack.")
    offsets = np.frombuffer(mv[pos:table_end], dtype=">u8").astype(np.uint64)
    return {
        "dtype": dtype,
        "shape": tuple(shape),
        "nframes": int(nframes),
        "block_size": int(block_size),
        "offsets": offsets,
        "data_start": table_end,
    }


def _chunk_region(buf, info, index):
    """Return a contiguous uint8 view of one chunk without copying it."""
    start = info["data_start"] + int(info["offsets"][index])
    stop = info["data_start"] + int(info["offsets"][index + 1])
    if stop > len(memoryview(buf)):
        raise ValueError("Truncated frame pack.")
    return np.frombuffer(memoryview(buf)[start:stop], dtype=np.uint8)


def _all_chunks_view(buf, info):
    """Return a contiguous uint8 view over every chunk without copying."""
    end = info["data_start"] + int(info["offsets"][-1])
    if end > len(memoryview(buf)):
        raise ValueError("Truncated frame pack.")
    mv = memoryview(buf)[info["data_start"] : end]
    return np.frombuffer(mv, dtype=np.uint8)


def pack_frames(frames, block_size=0):
    """Compress a stack of frames into a frame pack.

    Parameters
    ----------
    frames : array_like
        Array of shape ``(nframes,) + frame_shape``; the first axis indexes
        frames.  Any memory layout is accepted.
    block_size : int
        Bitshuffle block size in elements, 0 for the library default.

    Returns
    -------
    bytes
    """
    frames = np.asarray(frames)
    if frames.ndim < 2:
        raise ValueError("Need an array of shape (nframes, ...).")
    if frames.dtype.hasobject:
        raise TypeError("Object arrays cannot be packed.")
    nframes = frames.shape[0]
    frame_shape = frames.shape[1:]
    dtype = frames.dtype
    itemsize = dtype.itemsize
    if block_size == 0:
        block_size = _default_block_size(itemsize)
    if block_size % _BLOCKED_MULT:
        raise ValueError("block_size must be a multiple of %d." % _BLOCKED_MULT)

    # The batched worker wants one C-contiguous byte stream.  This also
    # collapses Fortran/strided/non-contiguous views and byte-swaps nothing:
    # big endian dtypes keep their in-memory byte order, which is all the
    # byte-level bitshuffle routine ever sees.
    contiguous = np.ascontiguousarray(frames)

    chunks, offsets, _nbytes = ext.pack_frames_batch(contiguous, block_size)
    header = _encode_header(dtype, frame_shape, nframes, block_size)
    offset_bytes = offsets.astype(">u8").tobytes()
    return header + offset_bytes + chunks.tobytes()


def read_frame(buf, index, info=None):
    """Decode a single frame from a frame pack."""
    if info is None:
        info = frame_info(buf)
    n = info["nframes"]
    if index < 0:
        index += n
    if not 0 <= index < n:
        raise IndexError("Frame index out of range.")
    data = _chunk_region(buf, info, index)
    out = np.empty(info["shape"], dtype=info["dtype"])
    ext.decompress_one_chunk(data, out, info["block_size"])
    return out


def unpack_frames(buf):
    """Decode every frame of a frame pack.

    Returns an array of shape ``(nframes,) + frame_shape``.
    """
    info = frame_info(buf)
    nframes = info["nframes"]
    shape = info["shape"]
    if nframes == 0:
        return np.empty((0,) + shape, dtype=info["dtype"])
    data = _all_chunks_view(buf, info)
    # One allocation for the whole result: no per-frame arrays, no stack().
    out = np.empty((nframes,) + shape, dtype=info["dtype"])
    ext.unpack_frames_batch(data, out, info["block_size"])
    return out
