#!/usr/bin/env python3
"""Cross-check ks_f64/ks_i64 CLI output against the independent reference."""
import os
import subprocess
import sys

sys.path.insert(0, "ref")
import ks_ref

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "target", "release")

PAIRS = [
    ("ks_i64", "dat/latency_ms.day1.tsv", "dat/latency_ms.day2.tsv", True),
    ("ks_i64", "dat/latency_ms.day1.tsv", "dat/latency_ms.day1_backfill.tsv", True),
    ("ks_f64", "dat/normal_0_1.tsv", "dat/normal_0_1.1.tsv", False),
    ("ks_f64", "dat/normal_0_1.tsv", "dat/normal_1_1.1.tsv", False),
    ("ks_f64", "dat/http_ttime.tsv", "dat/http_ttime.4.tsv", False),
    ("ks_f64", "dat/normal_0_2.tsv", "dat/normal_0_2.3.tsv", False),
    ("ks_f64", "dat/normal_1_1.tsv", "dat/normal_1_1.4.tsv", False),
]


def parse(path, integer):
    with open(os.path.join(ROOT, path)) as f:
        rows = [line.strip() for line in f if line.strip()]
    return [int(x) for x in rows] if integer else [float(x) for x in rows]


def main():
    ok = True
    for tool, p1, p2, integer in PAIRS:
        out = subprocess.check_output(
            [os.path.join(BIN, tool),
             os.path.join(ROOT, p1), os.path.join(ROOT, p2)],
            text=True)
        lines = out.splitlines()
        got = {
            "verdict": lines[0],
            "statistic": float(lines[1].split(" = ")[1]),
            "critical": float(lines[2].split(" = ")[1]),
            "prob": float(lines[3].split(" = ")[1]),
        }
        xs = parse(p1, integer)
        ys = parse(p2, integer)
        exp_d = ks_ref.ks_statistic(xs, ys)
        exp_p = ks_ref.reject_probability(exp_d, len(xs), len(ys))
        exp_c = ks_ref.critical_value(len(xs), len(ys), 0.95)
        exp_verdict = "different" if exp_p > 0.95 else "same"
        checks = [
            ("statistic", got["statistic"], exp_d),
            ("prob", got["prob"], exp_p),
            ("critical", got["critical"], exp_c),
        ]
        verdict_ok = exp_verdict in got["verdict"]
        print("%s %s %s" % (tool, p1, p2))
        for name, g, e in checks:
            good = (g == e) or abs(g - e) <= 1e-12 * max(1.0, abs(e))
            ok &= good
            print("  %-9s got=%.17g ref=%.17g %s" %
                  (name, g, e, "OK" if good else "MISMATCH"))
        ok &= verdict_ok
        print("  verdict   got=%s ref=%s %s" %
              (got["verdict"], exp_verdict, "OK" if verdict_ok else "MISMATCH"))
    print("ALL OK" if ok else "FAILURES PRESENT")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
