"""Short-time Fourier magnitudes on top of pocketfft (ctypes binding).

    stft_magnitude(x, n_fft, hop) -> ndarray, shape (frames, n_fft // 2 + 1)

Frames start at 0, hop, 2*hop, ... and only full frames are used, so
frames = 1 + (len(x) - n_fft) // hop (0 when the signal is shorter than one
frame).  Each frame is multiplied by a periodic Hann window before the
forward real FFT.  The result is a C-contiguous float64 array.
"""
import ctypes
import os

import numpy as np

__all__ = ["stft_magnitude", "hann"]

_HERE = os.path.dirname(os.path.abspath(__file__))
_lib = ctypes.CDLL(os.path.join(_HERE, "libpfstft.dylib" if os.uname().sysname == "Darwin" else "libpfstft.so"))
_dp = ctypes.POINTER(ctypes.c_double)
_lib.pf_rfft.argtypes = [_dp, ctypes.c_ssize_t, ctypes.c_size_t, _dp]
_lib.pf_rfft.restype = ctypes.c_int
_lib.pf_abs.argtypes = [_dp, ctypes.c_size_t, _dp]
_lib.pf_abs.restype = None
# Batched whole-call STFT: one entry point gathers/windows every frame with the
# input's own byte stride (negative strides allowed), runs the cached
# pocketfft plans and writes all magnitude rows at once.
_lib.pf_stft_mag.argtypes = [
    _dp,               # in: pointer to logical sample 0
    ctypes.c_ssize_t,  # in_stride: bytes between logical samples (signed)
    ctypes.c_size_t,   # nsamp
    ctypes.c_size_t,   # n_fft
    ctypes.c_size_t,   # hop
    _dp,               # win: n_fft periodic Hann doubles
    _dp,               # out: nframes * (n_fft // 2 + 1) float64
]
_lib.pf_stft_mag.restype = ctypes.c_int


def hann(n):
    """Periodic Hann window of length n."""
    k = np.arange(n, dtype=np.float64)
    return 0.5 - 0.5 * np.cos(2.0 * np.pi * k / n)


def stft_magnitude(x, n_fft, hop):
    x = np.asarray(x, dtype=np.float64)
    if x.ndim != 1:
        raise ValueError("x must be one-dimensional")
    n_fft = int(n_fft)
    hop = int(hop)
    if n_fft <= 0 or hop <= 0:
        raise ValueError("n_fft and hop must be positive")
    nbins = n_fft // 2 + 1
    nframes = 0 if x.shape[0] < n_fft else 1 + (x.shape[0] - n_fft) // hop
    out = np.empty((nframes, nbins), dtype=np.float64)
    win = hann(n_fft)
    rc = _lib.pf_stft_mag(
        x.ctypes.data_as(_dp),
        x.strides[0],
        x.shape[0],
        n_fft,
        hop,
        win.ctypes.data_as(_dp),
        out.ctypes.data_as(_dp),
    )
    if rc != 0:
        raise RuntimeError("pocketfft failed")
    return out
