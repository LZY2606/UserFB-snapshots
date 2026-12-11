#!/usr/bin/env python3
"""Emit hardcoded reference constants for Rust unit tests (independent impl)."""
import sys
sys.path.insert(0, "ref")
import ks_ref

print("# critical values (n1, n2, confidence)")
CASES = [
    (8, 8, 0.95),
    (16, 256, 0.95),
    (256, 16, 0.95),
    (256, 256, 0.95),
    (1000, 1000, 0.99),
    (50000, 48000, 0.95),
    (50000, 50003, 0.95),
    (300, 500, 0.90),
]
for n1, n2, conf in CASES:
    cv = ks_ref.critical_value(n1, n2, conf)
    print("((%d, %d, %.2f), %.17g)," % (n1, n2, conf, cv))

print("# kolmogorov cdf values (lambda)")
for lam in [1e-12, 1e-4, 0.0024899976293009597, 0.1, 0.5, 0.755, 0.756,
            1.0, 1.3581015292863658, 2.0, 10.0]:
    print("(%.17g, %.17g)," % (lam, ks_ref.kolmogorov_cdf(lam)))

print("# reject probabilities (statistic, n1, n2)")
for d, n1, n2 in [
    (0.0, 50000, 48000),
    (0.0034825, 50000, 48000),
    (0.0399169921875, 8192, 256),
    (0.361572265625, 8192, 256),
    (1.0, 8, 8),
    (1e-12, 100000, 100000),
]:
    p = ks_ref.reject_probability(d, n1, n2)
    print("((%.17g, %d, %d), %.17g)," % (d, n1, n2, p))
