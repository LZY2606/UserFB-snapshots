#!/usr/bin/env python3
"""Regenerate the post-deploy capture used to reproduce the dashboard report.

    python3 deploy_trace.py > deploy.trace          # statsd lines, as captured
    python3 deploy_trace.py --truth                 # exact stats of the same samples

The capture is one 10 s flush interval taken right after a rolling deploy:
api.checkout is still warming its caches, api.search is steady, and the
db.query client only ships about one in three timings (|@0.3).
"""
import math
import random
import sys


def samples():
    rnd = random.Random(20261209)
    out = []
    n = 12000
    for i in range(n):
        t = i / n
        warm = 380.0 * math.exp(-5.0 * t)
        out.append(("api.checkout", round(18.0 + warm + rnd.expovariate(1 / 4.0), 3), 1.0))
        out.append(("api.search", round(25.0 * math.exp(0.45 * rnd.gauss(0, 1)), 3), 1.0))
        if i % 3 == 0:
            out.append(("db.query", round(2.0 + rnd.expovariate(1 / 1.5), 3), 0.3))
    return out


def nearest_rank(sorted_vals, q):
    k = max(1, math.ceil(q * len(sorted_vals)))
    return sorted_vals[k - 1]


def main():
    data = samples()
    if "--truth" in sys.argv[1:]:
        by = {}
        for name, v, r in data:
            by.setdefault(name, []).append((v, r))
        for name in sorted(by):
            vals = sorted(v for v, _ in by[name])
            est = sum(1 / r for _, r in by[name])
            print(f"{name}: received={len(vals)} count(1/rate)={est:.0f} mean={sum(vals)/len(vals):.3f} "
                  f"min={vals[0]} max={vals[-1]} "
                  + " ".join(f"p{int(q*100)}={nearest_rank(vals, q)}" for q in (0.5, 0.95, 0.99)))
        return
    w = sys.stdout.write
    for name, v, r in data:
        w(f"{name}:{v}|ms|@{r}\n" if r < 1 else f"{name}:{v}|ms\n")


if __name__ == "__main__":
    main()
