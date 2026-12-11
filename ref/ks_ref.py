#!/usr/bin/env python3
"""Independent high(er)-quality reference for the two-sample KS test.

Pure stdlib, IEEE doubles. Statistic computed by sorted-merge counts (exact in
the sense of integer counts, one rounding at the end); the KS survival
function uses both standard series, switching to the complementary
theta-function series when the primary one would stop converging.
"""
import math
import sys


def ks_statistic(xs, ys):
    """Exact two-sample KS statistic via merge of sorted samples.

    Floating point inputs are ordered with a total order matching the Rust
    implementation: NaN values sort after every number and compare equal to
    one another; -0.0 and 0.0 compare equal. NaN is mapped to a comparable
    sentinel key so that tie-block walks (which rely on equality) terminate.
    """
    if xs and isinstance(xs[0], float):
        def key(v):
            isnan = isinstance(v, float) and math.isnan(v)
            return (isnan, 0.0 if isnan else v)
        kx = sorted(key(v) for v in xs)
        ky = sorted(key(v) for v in ys)
    else:
        kx = sorted(xs)
        ky = sorted(ys)

    n, m = len(kx), len(ky)
    i = j = 0
    d = 0.0
    while i < n or j < m:
        if j == m or (i < n and kx[i] < ky[j]):
            v = kx[i]
            while i < n and kx[i] == v:
                i += 1
        elif i == n or ky[j] < kx[i]:
            v = ky[j]
            while j < m and ky[j] == v:
                j += 1
        else:  # equal key present in both samples: advance both together
            v = kx[i]
            while i < n and kx[i] == v:
                i += 1
            while j < m and ky[j] == v:
                j += 1
        d = max(d, abs(i / n - j / m))
    return d


def kolmogorov_cdf(lam):
    """CDF F_K(lam) = P(K <= lam), using both convergent series."""
    if lam <= 0.0:
        return 0.0
    if lam <= 0.755:  # theta-function series, accurate for small lam
        s = 0.0
        k = 1
        coef = math.sqrt(2.0 * math.pi) / lam
        while True:
            term = math.exp(-((2 * k - 1) ** 2) * math.pi ** 2 /
                            (8.0 * lam * lam))
            s += term
            if term < 1e-17 or k > 10000:
                break
            k += 1
        return min(1.0, coef * s)
    # large lam: F = 1 - alternating survival series
    s = 0.0
    j = 1
    while True:
        term = 2.0 * math.exp(-2.0 * j * j * lam * lam)
        s += term if j % 2 == 1 else -term
        if term < 1e-17 or j > 10000:
            break
        j += 1
    return max(0.0, min(1.0, 1.0 - s))


def reject_probability(d, n1, n2):
    """Matches the library convention: F_K(lambda), the Kolmogorov CDF."""
    ne = math.sqrt(n1 * n2 / (n1 + n2))
    lam = (ne + 0.12 + 0.11 / ne) * d
    return kolmogorov_cdf(lam)


def critical_value(n1, n2, confidence):
    lo, hi = 0.0, 1.0
    for _ in range(200):
        mid = (lo + hi) * 0.5
        if mid == lo or mid == hi:
            return mid
        if reject_probability(mid, n1, n2) > confidence:
            hi = mid
        else:
            lo = mid
    return hi


def load(path):
    with open(path) as f:
        return [float(line) for line in f if line.strip()]


if __name__ == "__main__":
    xs = load(sys.argv[1])
    ys = load(sys.argv[2])
    conf = float(sys.argv[3]) if len(sys.argv) > 3 else 0.95
    d = ks_statistic(xs, ys)
    p = reject_probability(d, len(xs), len(ys))
    c = critical_value(len(xs), len(ys), conf)
    print("n1=%d n2=%d" % (len(xs), len(ys)))
    print("statistic = %.17g" % d)
    print("reject probability = %.17g" % p)
    print("critical value = %.17g" % c)
    print("rejected = %s" % (p > conf))
