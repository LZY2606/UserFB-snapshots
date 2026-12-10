#!/usr/bin/env python
"""Pack and unpack a synthetic detector stream and report time and memory.

    python tools/framepack_bench.py [--frames N] [--shape H W] [--dtype DT]
"""
from __future__ import print_function

import argparse
import resource
import sys
import time

import numpy as np

from bitshuffle import framepack


def _maxrss_mib():
    rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    if sys.platform == "darwin":
        return rss / 2.0**20
    return rss / 2.0**10


def make_stream(nframes, shape, dtype, seed=1234):
    rng = np.random.default_rng(seed)
    yy, xx = np.mgrid[0 : shape[0], 0 : shape[1]]
    beam = 400.0 * np.exp(-((yy - shape[0] / 2.0) ** 2 + (xx - shape[1] / 3.0) ** 2) / 60.0)
    pedestal = 100.0 + 3.0 * rng.standard_normal(shape)
    frames = np.empty((nframes,) + tuple(shape), dtype=dtype)
    step = 2048
    for start in range(0, nframes, step):
        stop = min(start + step, nframes)
        drift = 20.0 * np.arange(start, stop)[:, None, None] / max(nframes, 1)
        lam = pedestal + beam[None] * rng.uniform(0.8, 1.2, (stop - start, 1, 1)) + drift
        frames[start:stop] = rng.poisson(np.clip(lam, 0, None))
    return frames


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--frames", type=int, default=60000)
    p.add_argument("--shape", type=int, nargs=2, default=(24, 40))
    p.add_argument("--dtype", default="<u2")
    p.add_argument("--block-size", type=int, default=0)
    args = p.parse_args(argv)

    frames = make_stream(args.frames, tuple(args.shape), np.dtype(args.dtype))
    rss0 = _maxrss_mib()

    t0 = time.perf_counter()
    blob = framepack.pack_frames(frames, args.block_size)
    t1 = time.perf_counter()
    rss1 = _maxrss_mib()
    out = framepack.unpack_frames(blob)
    t2 = time.perf_counter()
    rss2 = _maxrss_mib()
    one = framepack.read_frame(blob, args.frames // 2)

    ok = (
        out.shape == frames.shape
        and out.dtype == frames.dtype
        and np.array_equal(out, frames)
        and np.array_equal(one, frames[args.frames // 2])
    )
    print("frames      %d x %s %s" % (args.frames, tuple(args.shape), np.dtype(args.dtype).str))
    print("raw         %.1f MiB, packed %.1f MiB" % (frames.nbytes / 2.0**20, len(blob) / 2.0**20))
    print("pack        %.3f s" % (t1 - t0))
    print("unpack      %.3f s" % (t2 - t1))
    print("total       %.3f s" % (t2 - t0))
    print("peak rss    %.1f MiB (stream ready %.1f, after pack %.1f)" % (rss2, rss0, rss1))
    print("roundtrip   %s" % ("ok" if ok else "MISMATCH"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
