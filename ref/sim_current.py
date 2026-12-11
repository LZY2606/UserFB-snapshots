#!/usr/bin/env python3
"""Faithful simulation of the CURRENT Rust algorithm to locate the tie bug."""
import bisect
import sys


def ecdf_value(sorted_samples, t):
    # Rust binary_search semantics + walk to last equal
    idx = bisect.bisect_left(sorted_samples, t)
    if idx < len(sorted_samples) and sorted_samples[idx] == t:
        while idx + 1 < len(sorted_samples) and sorted_samples[idx + 1] == t:
            idx += 1
        n_leq = idx + 1
    else:
        n_leq = idx
    return n_leq / len(sorted_samples)


def current_statistic(xs, ys):
    sx = sorted(xs)
    sy = sorted(ys)
    n, m = len(sx), len(sy)
    stat = 0.0
    for k, x in enumerate(sx):
        diff = abs((k + 1) / n - ecdf_value(sy, x))
        stat = max(stat, diff)
    for k, y in enumerate(sy):
        diff = abs(ecdf_value(sx, y) - (k + 1) / m)
        stat = max(stat, diff)
    return stat


def load(path):
    with open(path) as f:
        return [int(line) for line in f if line.strip()]


if __name__ == "__main__":
    sys.path.insert(0, "ref")
    import ks_ref
    xs = load(sys.argv[1])
    ys = load(sys.argv[2])
    print("current algorithm:", current_statistic(xs, ys))
    print("exact merge:      ", ks_ref.ks_statistic(xs, ys))
