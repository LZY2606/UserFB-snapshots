#!/usr/bin/env python3
"""Feature-extraction workload: STFT magnitudes of a synthetic recording.

Usage: python3 python/bench_stft.py [--seconds 60]
Prints CPU time, peak RSS growth during the call, and the max relative error
against numpy.fft on the same windowed frames.
"""
import argparse
import os
import resource
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pfstft  # noqa: E402

CONFIGS = [(400, 160), (512, 128), (2048, 512)]


def maxrss():
    r = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    return r if sys.platform == "darwin" else r * 1024


def reference(x, n_fft, hop):
    nfr = 0 if len(x) < n_fft else 1 + (len(x) - n_fft) // hop
    out = np.empty((nfr, n_fft // 2 + 1))
    win = pfstft.hann(n_fft)
    for s in range(0, nfr, 256):
        idx = np.arange(s, min(nfr, s + 256))[:, None] * hop + np.arange(n_fft)[None, :]
        out[s:s + len(idx)] = np.abs(np.fft.rfft(x[idx] * win, axis=1))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=60.0)
    args = ap.parse_args()
    rng = np.random.default_rng(1219)
    sr = 16000
    n = int(args.seconds * sr)
    t = np.arange(n) / sr
    stereo = np.empty((n, 2))
    stereo[:, 0] = 0.3 * np.sin(2 * np.pi * 440 * t) + 0.05 * rng.standard_normal(n)
    stereo[:, 1] = 0.2 * np.sin(2 * np.pi * 1000 * t) + 0.05 * rng.standard_normal(n)
    left = stereo[:, 0]          # strided view, as delivered by the decoder
    pfstft.stft_magnitude(left[:4096], 512, 128)
    for n_fft, hop in CONFIGS:
        before = maxrss()
        c0 = time.process_time()
        mag = pfstft.stft_magnitude(left, n_fft, hop)
        cpu = time.process_time() - c0
        grow = max(0, maxrss() - before - mag.nbytes) / 2**20
        ref = reference(left, n_fft, hop)
        err = float(np.max(np.abs(mag - ref)) / np.max(np.abs(ref)))
        print("n_fft=%-5d hop=%-4d frames=%-6d cpu=%8.1f ms  %8.0f frames/s  rss_growth=%6.1f MiB  max_rel_err=%.2e"
              % (n_fft, hop, mag.shape[0], cpu * 1e3, mag.shape[0] / max(cpu, 1e-9), grow, err))


if __name__ == "__main__":
    main()
