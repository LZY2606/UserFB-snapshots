#!/usr/bin/env python3
"""Randomized differential testing of the Rust crate against the Python ref.

All cases are streamed to a single long-running ks_dump process over stdin,
so thousands of cases run without process-spawn overhead. Covers varied sizes
(including the 8-element minimum), heavy ties, extreme values, f64
NaN/infinity/-0.0, shuffled inputs, and sample swapping. The Rust process must
never panic and every numeric result must match the independent reference.
"""
import math
import os
import random
import subprocess
import sys

sys.path.insert(0, "ref")
import ks_ref

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DUMP = os.path.join(ROOT, "target", "release", "ks_dump")

TRIALS = int(sys.argv[1]) if len(sys.argv) > 1 else 1000
rng = random.Random(20261212)


def int_sample():
    n = rng.randint(8, 400)
    style = rng.choice(["heavy_ties", "some_ties", "unique", "extremes"])
    if style == "heavy_ties":
        span = rng.randint(1, 8)
        return [rng.randint(0, span) for _ in range(n)]
    if style == "some_ties":
        return [rng.randint(-50, 50) for _ in range(n)]
    if style == "unique":
        return rng.sample(range(-10_000_000, 10_000_000), n)
    pool = [0, 1, -1, 2 ** 63 - 1, -(2 ** 63), 2 ** 31, -(2 ** 31), 17, -17]
    return [rng.choice(pool) for _ in range(n)]


def float_sample():
    n = rng.randint(8, 400)
    style = rng.choice(["heavy_ties", "normalish", "unique", "specials"])
    if style == "heavy_ties":
        vals = [0.0, 1.0, -1.0, 0.5, -0.5]
        return [rng.choice(vals) for _ in range(n)]
    if style == "normalish":
        return [rng.gauss(0.0, 3.0) for _ in range(n)]
    if style == "unique":
        return [rng.uniform(-1e6, 1e6) + i * 1e-9 for i in range(n)]
    pool = [0.0, -0.0, float("inf"), float("-inf"), float("nan"),
            1.0, -1.0, 1e-300, -1e-300, 3.14159]
    return [rng.choice(pool) for _ in range(n)]


def close(a, b):
    if a == b:
        return True
    if math.isnan(a) and math.isnan(b):
        return True
    return abs(a - b) <= 2e-15 * max(1.0, abs(a), abs(b))


def main():
    # Build the full case list first, including swapped and shuffled variants.
    cases = []  # (mode, confidence, xs, ys, expect_swapped_equal)
    for _ in range(TRIALS):
        confidence = rng.choice([0.90, 0.95, 0.99, 0.5, 0.01, 0.999])
        for mode, sampler in (("i64", int_sample), ("f64", float_sample)):
            xs = sampler()
            ys = sampler()
            cases.append((mode, confidence, xs, ys))
            cases.append((mode, confidence, ys, xs))  # swapped
            sx, sy = xs[:], ys[:]
            rng.shuffle(sx)
            rng.shuffle(sy)
            cases.append((mode, confidence, sx, sy))  # shuffled

    stdin_lines = []
    for mode, confidence, xs, ys in cases:
        stdin_lines.append("%s\t%s\t%s\t%s" %
                           (mode, repr(confidence),
                            ",".join(map(repr, xs)),
                            ",".join(map(repr, ys))))

    proc = subprocess.run([DUMP], input="\n".join(stdin_lines) + "\n",
                          text=True, capture_output=True)
    if proc.returncode != 0:
        raise AssertionError("Rust process panicked:\n" + proc.stderr)
    result_lines = proc.stdout.splitlines()
    if len(result_lines) != len(cases):
        raise AssertionError(
            "expected %d result lines, got %d\nstderr=%s" %
            (len(cases), len(result_lines), proc.stderr))

    for idx, ((mode, confidence, xs, ys), line) in enumerate(zip(cases, result_lines)):
        stat, prob, crit, rejected = line.split("\t")
        got = (float(stat), float(prob), float(crit), rejected == "1")

        exp_d = ks_ref.ks_statistic(xs, ys)
        exp_p = ks_ref.reject_probability(exp_d, len(xs), len(ys))
        exp_c = ks_ref.critical_value(len(xs), len(ys), confidence)
        exp_rejected = exp_p > confidence

        assert close(got[0], exp_d), \
            "case %d statistic mismatch %r vs %r\nxs=%r\nys=%r" % (idx, got[0], exp_d, xs, ys)
        assert close(got[1], exp_p), \
            "case %d prob mismatch %r vs %r" % (idx, got[1], exp_p)
        assert close(got[2], exp_c), \
            "case %d critical mismatch %r vs %r" % (idx, got[2], exp_c)
        assert got[3] == exp_rejected, \
            "case %d verdict mismatch %r vs %r" % (idx, got[3], exp_rejected)

        # Every third case is a swapped/shuffled variant: its result must be
        # bit-identical to the original case's result.
        if idx % 3 != 0:
            base = result_lines[idx - (idx % 3)]
            assert line == base, \
                "case %d not invariant under swap/shuffle:\n%s\nvs\n%s" % (idx, line, base)

    print("ALL %d RANDOMIZED CASES OK (%.0f trials x i64/f64 x 3 variants)" %
          (len(cases), TRIALS))


if __name__ == "__main__":
    main()
