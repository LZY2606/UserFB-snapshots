"""Extreme-event extraction on a tide-gauge style record.

Hourly readings 1970-1999 (with instrument outages) followed by 6-minute
readings 2000-2004, stitched into one series, as delivered by many gauges.

    PYTHONPATH=src python3 examples/stitched_record.py
"""
import time
import warnings

import numpy as np
import pandas as pd

from pyextremes import get_extremes

warnings.simplefilter("ignore")


def record(seed=2024):
    rng = np.random.default_rng(seed)
    hourly = pd.date_range("1970-01-01", "2000-01-01", freq="h", inclusive="left")
    sixmin = pd.date_range("2000-01-01", "2005-01-01", freq="6min", inclusive="left")
    keep = np.ones(len(hourly), dtype=bool)
    for start, length in (("1977-02-01", "9D"), ("1983-10-10", "75D"), ("1991-05-20", "36h")):
        a = pd.Timestamp(start)
        keep &= ~((hourly >= a) & (hourly < a + pd.Timedelta(length)))
    index = hourly[keep].append(sixmin)
    t_h = (index.as_unit("s").asi8 - index.as_unit("s").asi8[0]) / 3600.0
    dt = np.diff(t_h, prepend=t_h[0])
    a = np.exp(-dt / 30.0)
    eps = rng.standard_normal(len(index)) * 0.35 * np.sqrt(1 - a * a)
    surge = np.empty(len(index))
    x = 0.0
    for k in range(len(index)):
        x = a[k] * x + eps[k]
        surge[k] = x
    tide = 0.7 * np.cos(2 * np.pi * t_h / 12.42)
    return pd.Series(np.round(tide + surge, 3), index=index, name="water level [m]")


def main():
    ts = record()
    threshold = float(ts.quantile(0.995))
    print(f"{len(ts):,d} readings, {ts.index[0]} .. {ts.index[-1]}, threshold {threshold:.3f} m")

    hourly_era = ts[ts.index < "2000-01-01"]
    alone = get_extremes(hourly_era, "POT", "high", threshold=threshold, r="24h")
    stitched = get_extremes(ts, "POT", "high", threshold=threshold, r="24h")
    in_era = stitched[stitched.index < "2000-01-01"]
    print(f"POT events 1970-1999, hourly part alone : {len(alone)}")
    print(f"POT events 1970-1999, full stitched     : {len(in_era)}")
    print(f"POT events 2000-2004, full stitched     : {len(stitched) - len(in_era)}")

    t0 = time.process_time()
    bm = get_extremes(ts, "BM", "high", block_size="7D", errors="ignore")
    t1 = time.process_time()
    for q in np.linspace(0.98, 0.999, 20):
        get_extremes(ts, "POT", "high", threshold=float(ts.quantile(q)), r="24h")
    t2 = time.process_time()
    print(f"weekly block maxima: {len(bm)} blocks, {t1 - t0:.2f} s CPU")
    print(f"POT scan over 20 thresholds: {t2 - t1:.2f} s CPU")


if __name__ == "__main__":
    main()
