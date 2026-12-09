"""Replay a synthetic click-event stream through the deduper.

    make pylib && python3 python/dedupe_demo.py [n_ids]

Prints how many replayed ids were wrongly reported as new, the false
positive rate on fresh ids, and the CPU time spent in the filter calls.
"""

import os
import resource
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cuckoo import CuckooFilter, FilterFull  # noqa: E402


def cpu():
    r = resource.getrusage(resource.RUSAGE_SELF)
    return r.ru_utime + r.ru_stime


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 400000
    rng = np.random.default_rng(20211112)
    ids = rng.integers(0, 2**63, size=n, dtype=np.uint64)
    fresh = rng.integers(0, 2**63, size=n, dtype=np.uint64)

    f = CuckooFilter(capacity=n, seed=7)
    t0 = cpu()
    seen_first = f.check_and_add(ids)
    t1 = cpu()
    replay = f.contains_many(ids)
    fp = f.contains_many(fresh)
    t2 = cpu()

    print("ids=%d stored=%d table=%d KiB" % (n, len(f), f.nbytes // 1024))
    print("first pass reported as seen: %d" % int(seen_first.sum()))
    print("replayed ids reported as new: %d" % int((~replay).sum()))
    print("fresh ids reported as seen: %d (%.4f%%)" % (int(fp.sum()), 100.0 * fp.mean()))
    try:
        again = f.check_and_add(ids[: n // 2])
        print("second pass over half the ids, reported as new: %d" % int((~again).sum()))
    except FilterFull as e:
        print("second pass over half the ids failed: %s" % e)
    print("cpu: check_and_add %.3fs (%.0f ns/id), lookups %.3fs (%.0f ns/id)"
          % (t1 - t0, 1e9 * (t1 - t0) / n, t2 - t1, 1e9 * (t2 - t1) / (2 * n)))


if __name__ == "__main__":
    main()
