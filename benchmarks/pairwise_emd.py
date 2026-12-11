# /usr/bin/env python3
"""Pairwise exact Wasserstein distances between many small point clouds.

Mimics a retrieval / clustering workload: every object is a small weighted
point cloud stored in float32, distances are computed for all pairs with
``ot.emd2`` and an ``ot.dist`` ground cost.  A single large problem whose
cost matrix comes from a transposed float32 computation is solved last.

Run from the repository root: ``python benchmarks/pairwise_emd.py``.
"""

import hashlib
import os
import resource
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import ot  # noqa: E402


def rss_mib():
    r = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    return r / (1024.0 * 1024.0) if sys.platform == "darwin" else r / 1024.0


def make_clouds(k, rng):
    clouds = []
    for _ in range(k):
        n = int(rng.integers(6, 25))
        x = rng.normal(size=(n, 2)).astype(np.float32)
        w = rng.random(n).astype(np.float32)
        w[rng.random(n) < 0.15] = 0
        w[0] += 0.1
        clouds.append((x, w / w.sum()))
    return clouds


def main():
    rng = np.random.default_rng(20261211)
    clouds = make_clouds(110, rng)
    h = hashlib.sha256()
    t0 = time.perf_counter()
    pairs = 0
    for i in range(len(clouds)):
        xi, wi = clouds[i]
        for j in range(i + 1, len(clouds)):
            xj, wj = clouds[j]
            d = ot.emd2(wi, wj, ot.dist(xi, xj))
            h.update(np.float64(d).tobytes())
            pairs += 1
    dt = time.perf_counter() - t0
    print(f"pairs {pairs}  total {dt:.2f}s  {dt / pairs * 1e6:.1f} us/pair")
    print(f"digest {h.hexdigest()[:16]}")

    n = 1400
    x = rng.normal(size=(n, 3)).astype(np.float32)
    y = rng.normal(size=(n, 3)).astype(np.float32)
    a = np.full(n, 1.0 / n, dtype=np.float32)
    M = ot.dist(y, x).T  # cost computed the other way round
    before = rss_mib()
    t0 = time.perf_counter()
    c = ot.emd2(a, a, M)
    dt = time.perf_counter() - t0
    after = rss_mib()
    print(f"large n={n}: cost {float(c):.6f}  {dt:.2f}s  peak RSS {after:.0f} MiB (+{after - before:.0f} MiB during solve)")


if __name__ == "__main__":
    main()
