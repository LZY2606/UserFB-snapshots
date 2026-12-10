"""Tests for the frame pack format and the batched pack/unpack path.

The on-disk format must stay byte identical to the original per-frame
implementation, so these tests rebuild the expected pack with the original
algorithm (one ``ext.compress_lz4`` call per frame) and compare bytes.
"""
from __future__ import absolute_import, division, print_function

import struct

import numpy as np
import pytest

from bitshuffle import ext, framepack


def _reference_pack(frames, block_size):
    """The original, deliberately simple pack algorithm used as an oracle."""
    frames = np.ascontiguousarray(frames)
    itemsize = frames.dtype.itemsize
    if block_size == 0:
        block_size = framepack._default_block_size(itemsize)
    chunks = []
    for frame in frames:
        comp = ext.compress_lz4(np.ascontiguousarray(frame), block_size)
        head = struct.pack(">QI", frame.nbytes, block_size * itemsize)
        chunks.append(head + comp.tobytes())
    offsets = np.zeros(frames.shape[0] + 1, dtype=">u8")
    offsets[1:] = np.cumsum([len(c) for c in chunks])
    header = framepack._encode_header(frames.dtype, frames.shape[1:],
                                      frames.shape[0], block_size)
    return header + offsets.tobytes() + b"".join(chunks)


DTYPES = ["<u2", ">u2", "<i4", ">i4", "<f4", "<u1", "<i8", "<f8", "S5"]
SHAPES = [(24, 40), (7, 13), (3, 5), (1, 1), (10,)]
BLOCK_SIZES = [0, 8, 128, 256]


def _make(shape, dtype, n=37):
    rng = np.random.default_rng(abs(hash((dtype, shape))) % (2**32))
    data = rng.integers(0, 200, size=(n,) + shape)
    return data.astype(dtype)


@pytest.mark.parametrize("dtype", DTYPES)
@pytest.mark.parametrize("shape", SHAPES)
@pytest.mark.parametrize("block_size", BLOCK_SIZES)
def test_pack_is_byte_identical_to_reference(dtype, shape, block_size):
    frames = _make(shape, dtype)
    expected = _reference_pack(frames, block_size)
    assert framepack.pack_frames(frames, block_size) == expected


@pytest.mark.parametrize("dtype", DTYPES)
@pytest.mark.parametrize("block_size", BLOCK_SIZES)
def test_roundtrip_and_single_read(dtype, block_size):
    frames = _make((24, 40), dtype, n=50)
    pack = framepack.pack_frames(frames, block_size)
    out = framepack.unpack_frames(pack)
    assert out.shape == frames.shape
    assert out.dtype == frames.dtype
    assert out.flags.writeable
    assert out.view(np.uint8).tobytes() == frames.view(np.uint8).tobytes()
    for index in (0, 1, -1, -2, 49):
        one = framepack.read_frame(pack, index)
        assert one.flags.writeable
        assert one.view(np.uint8).tobytes() == \
            frames[index].view(np.uint8).tobytes()


def test_input_layouts_accepted():
    base = _make((24, 40), "<u2", n=64)
    variants = {
        "strided": base[::2][::-1],
        "fortran": np.asfortranarray(base),
        "inner_slice": base[:, 4:20, 4:36],
    }
    for label, arr in variants.items():
        expected = _reference_pack(arr, 0)
        assert framepack.pack_frames(arr) == expected, label
        out = framepack.unpack_frames(expected)
        assert out.view(np.uint8).tobytes() == \
            np.ascontiguousarray(arr).view(np.uint8).tobytes(), label


@pytest.mark.parametrize("nelem", [1, 3, 7, 9, 15, 17, 100, 1001])
def test_element_count_not_multiple_of_eight(nelem):
    frames = _make((nelem,), "<u2", n=20)
    for block_size in (0, 8, 16):
        pack = framepack.pack_frames(frames, block_size)
        assert pack == _reference_pack(frames, block_size)
        out = framepack.unpack_frames(pack)
        assert out.view(np.uint8).tobytes() == frames.view(np.uint8).tobytes()


def test_zero_frames():
    z = np.empty((0, 24, 40), dtype="<u2")
    pack = framepack.pack_frames(z)
    assert isinstance(pack, bytes)
    assert pack == _reference_pack(z, 0)
    out = framepack.unpack_frames(pack)
    assert out.shape == (0, 24, 40)
    assert out.dtype == z.dtype
    with pytest.raises(IndexError):
        framepack.read_frame(pack, 0)
    with pytest.raises(IndexError):
        framepack.read_frame(pack, -1)


def test_buffer_types_accepted():
    frames = _make((24, 40), "<u2", n=10)
    pack = framepack.pack_frames(frames)
    for ctor in (bytes, bytearray, memoryview):
        buf = ctor(pack)
        out = framepack.unpack_frames(buf)
        assert out.view(np.uint8).tobytes() == frames.view(np.uint8).tobytes()
        info = framepack.frame_info(buf)
        assert info["nframes"] == 10
        assert isinstance(info["offsets"], np.ndarray)


def test_bad_magic():
    pack = framepack.pack_frames(_make((4, 4), "<u2", n=5))
    bad = b"XXXX" + pack[4:]
    with pytest.raises(ValueError):
        framepack.frame_info(bad)
    with pytest.raises(ValueError):
        framepack.unpack_frames(bad)


def test_truncated_offset_table():
    pack = framepack.pack_frames(_make((4, 4), "<u2", n=5))
    info = framepack.frame_info(pack)
    with pytest.raises(ValueError):
        framepack.frame_info(pack[: info["data_start"] - 8])


def test_shape_chunk_mismatch():
    pack = bytearray(framepack.pack_frames(_make((4, 4), "<u2", n=5)))
    info = framepack.frame_info(bytes(pack))
    dlen = pack[5]
    shape_pos = 6 + dlen + 1
    dims = struct.unpack_from(">%dI" % len(info["shape"]), pack, shape_pos)
    struct.pack_into(">%dI" % len(dims), pack, shape_pos,
                     *(d * 2 for d in dims))
    with pytest.raises(ValueError):
        framepack.unpack_frames(bytes(pack))
    with pytest.raises(ValueError):
        framepack.read_frame(bytes(pack), 0)


def test_index_out_of_range():
    pack = framepack.pack_frames(_make((4, 4), "<u2", n=5))
    with pytest.raises(IndexError):
        framepack.read_frame(pack, 5)
    with pytest.raises(IndexError):
        framepack.read_frame(pack, -6)


def test_truncated_chunks():
    pack = framepack.pack_frames(_make((4, 4), "<u2", n=5))
    with pytest.raises(ValueError):
        framepack.unpack_frames(pack[:-8])


def test_bad_block_size_argument():
    frames = _make((4, 4), "<u2", n=5)
    with pytest.raises(ValueError):
        framepack.pack_frames(frames, 7)


def test_pack_returns_bytes():
    pack = framepack.pack_frames(_make((4, 4), "<u2", n=2))
    assert isinstance(pack, bytes)


def test_existing_packs_remain_readable():
    # A pack built by the reference (per-frame) writer must read identically.
    frames = _make((24, 40), ">i4", n=12)
    old_pack = _reference_pack(frames, 0)
    out = framepack.unpack_frames(old_pack)
    assert out.dtype == frames.dtype
    assert out.view(np.uint8).tobytes() == frames.view(np.uint8).tobytes()
