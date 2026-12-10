#!/usr/bin/env python3
"""Compare a verify_driver CSV against a ref_model JSON with the task's
tolerance-band criterion:  ratio = |calc-ref| / (atol + rtol*|ref|)."""
import csv
import json
import sys
import os

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.dirname(HERE)

OBJECTS = ["M1", "M2", "M3", "T1"]
SPECS = ["NH2CL", "NHCL2", "HOCL", "NH3", "I"]


def load_csv(path):
    rows = {}
    with open(path) as f:
        r = csv.reader(f)
        header = next(r)
        for row in r:
            if not row or row[0].startswith("RUN_ERROR") or row[0].startswith("SETUP"):
                print("BAD ROW:", row)
                continue
            h = int(row[0])
            vals = {}
            idx = 1
            for o in OBJECTS:
                for s in SPECS:
                    vals[(o, s)] = float(row[idx]); idx += 1
            rows[h] = vals
    return rows


def main():
    csv_name = sys.argv[1] if len(sys.argv) > 1 else "verify_opt4_300.csv"
    json_name = sys.argv[2] if len(sys.argv) > 2 else "ref_default300.json"
    rtol = float(sys.argv[3]) if len(sys.argv) > 3 else 1e-4
    atol = float(sys.argv[4]) if len(sys.argv) > 4 else 1e-8
    calc = load_csv(os.path.join(BUILD, csv_name))
    with open(os.path.join(HERE, json_name)) as f:
        ref = json.load(f)["objects"]

    worst = []
    max_ratio = 0.0
    for h in sorted(calc):
        for o in OBJECTS:
            for s in SPECS:
                cv = calc[h][(o, s)]
                rv = ref[o][str(h)][s]
                band = atol + rtol * abs(rv)
                ratio = abs(cv - rv) / band if band > 0 else float("inf")
                worst.append((ratio, h, o, s, cv, rv, abs(cv - rv), band))
                if ratio > max_ratio:
                    max_ratio = ratio
    worst.sort(reverse=True)
    print("=== %s vs %s  (rtol=%g atol=%g) ===" % (csv_name, json_name, rtol, atol))
    print("MAX band ratio over %d point-hours: %.3f  (limit 2.5)" %
          (len(worst), max_ratio))
    print("Top 15 deviations (ratio, h, obj, spec, calc, ref, absdiff, band):")
    for w in worst[:15]:
        print("  ratio=%7.3f h=%2d %s %-6s calc=%.6e ref=%.6e d=%.3e band=%.3e" % w)
    # counts above thresholds
    for thr in (1.0, 1.4, 2.5):
        n = sum(1 for w in worst if w[0] > thr)
        print("points with ratio > %.1f: %d / %d" % (thr, n, len(worst)))


if __name__ == "__main__":
    main()
