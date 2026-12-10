"""Per-event 3D histograms the way the trigger monitor calls them.

Each event is a small (N, 3) float32 array straight from the reader; every
event gets its own histogramdd call. Prints the time per call and checks the
events that carry NaN readings against histogram2d on the same columns.
"""
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from fast_histogram import histogram2d, histogramdd  # noqa: E402

rng = np.random.default_rng(int(os.environ.get("SEED", "4242")))
BINS = (16, 16, 8)
RANGE = [(-4.0, 4.0), (-4.0, 4.0), (0.0, 12.0)]
events = []
for _ in range(4000):
    n = int(rng.integers(150, 600))
    ev = np.empty((n, 3), dtype=np.float32)
    ev[:, 0] = rng.normal(0, 1.2, n)
    ev[:, 1] = rng.normal(0, 1.2, n)
    ev[:, 2] = rng.exponential(2.5, n)
    if rng.random() < 0.05:
        ev[rng.integers(0, n, 3), int(rng.integers(0, 2))] = np.nan
    events.append(ev)

for ev in events[:200]:
    histogramdd(ev, BINS, RANGE)
t0 = time.process_time()
for _ in range(3):
    for ev in events:
        histogramdd(ev, BINS, RANGE)
dt = (time.process_time() - t0) / (3 * len(events))
print("histogramdd per event: %.2f us" % (dt * 1e6))

bad = 0
for ev in events:
    if np.isnan(ev).any():
        a = histogramdd(ev[:, :2], BINS[:2], RANGE[:2])
        b = histogram2d(ev[:, 0], ev[:, 1], BINS[:2], RANGE[:2])
        bad += not np.array_equal(a, b)
print("events where histogramdd and histogram2d disagree: %d" % bad)
