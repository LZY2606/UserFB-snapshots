#!/usr/bin/env python3
"""Brute-force the smallest tie case where the current algorithm is wrong."""
import itertools
import sys
sys.path.insert(0, "ref")
from sim_current import current_statistic
from ks_ref import ks_statistic


def search(max_n=6, values=3):
    for n in range(1, max_n + 1):
        for m in range(1, max_n + 1):
            for xs in itertools.product(range(values), repeat=n):
                for ys in itertools.product(range(values), repeat=m):
                    cur = current_statistic(list(xs), list(ys))
                    exact = ks_statistic(list(xs), list(ys))
                    if abs(cur - exact) > 1e-15:
                        return xs, ys, cur, exact
    return None


if __name__ == "__main__":
    found = search()
    print(found)
