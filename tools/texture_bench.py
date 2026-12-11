#!/usr/bin/env python3
"""Rough timing of the LBP texture features used by the tile classifier.

Usage (from the source tree, after building the extensions):

    PYTHONPATH=. python3 tools/texture_bench.py [tiles|scan|all]

``tiles``: 64x64 uint8 tiles, multi-scale LBP histograms (what the tile
classifier calls per tile).
``scan``: one 1024x1024 uint8 field, LBP transform + histogram.

Each scenario runs in its own subprocess and prints CPU seconds and the
process' peak RSS.
"""
import os
import resource
import subprocess
import sys
import time

SCALES = [(1, 8), (2, 16), (3, 24)]


def run_tiles():
    import numpy as np
    import mahotas.features
    rng = np.random.default_rng(7)
    tiles = [rng.integers(0, 256, (64, 64)).astype(np.uint8) for _ in range(8)]
    t0 = time.process_time()
    total = 0
    for tile in tiles:
        for r, p in SCALES:
            total += len(mahotas.features.lbp(tile, r, p))
    return time.process_time() - t0, f'tiles={len(tiles)} scales={SCALES} feature_len_total={total}'


def run_scan():
    import numpy as np
    import mahotas.features
    from mahotas.features.lbp import lbp_transform
    rng = np.random.default_rng(11)
    field = rng.integers(0, 256, (1024, 1024)).astype(np.uint8)
    t0 = time.process_time()
    codes = lbp_transform(field, 2, 16)
    hist = mahotas.features.lbp(field, 2, 16)
    return time.process_time() - t0, f'codes={codes.shape} hist_len={len(hist)} hist_sum={int(hist.sum())}'


def child(name):
    cpu, info = {'tiles': run_tiles, 'scan': run_scan}[name]()
    rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    if sys.platform != 'darwin':
        rss *= 1024
    print(f'{name}: {info} cpu_s={cpu:.3f} peak_rss_mb={rss / 2**20:.1f}', flush=True)


def main():
    if len(sys.argv) > 2 and sys.argv[1] == '--child':
        child(sys.argv[2])
        return
    which = sys.argv[1] if len(sys.argv) > 1 else 'all'
    names = ['tiles', 'scan'] if which == 'all' else [which]
    for name in names:
        subprocess.run([sys.executable, os.path.abspath(__file__), '--child', name], check=True)


if __name__ == '__main__':
    main()
