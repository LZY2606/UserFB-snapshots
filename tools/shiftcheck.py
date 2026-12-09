#!/usr/bin/env python3
"""Compare models trained on raw columns vs. the same columns with each
column's mean subtracted (-R -B 1, so the intercept is not penalized).

usage: python3 tools/shiftcheck.py [--rows N] [--seed S] [--offset V] [--solvers 0,6]
Run from the repository root after `make`.
"""
import argparse, math, os, random, resource, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def make_rows(n, seed, offset):
    r = random.Random(seed)
    d_dense, d_sparse = 12, 6
    w = [r.gauss(0, 1) for _ in range(d_dense + d_sparse)]
    offs = [0.0] * d_dense
    for j in range(0, d_dense, 3):
        offs[j] = offset * (1 + j)  # a few columns sit far from zero
    rows = []
    for _ in range(n):
        feats = {}
        z = -2.0
        for j in range(d_dense):
            v = r.gauss(0, 1)
            z += 0.6 * w[j] * v
            feats[j + 1] = v + offs[j]
        for k in range(d_sparse):
            if r.random() < 0.4:  # present only for some rows
                v = r.gauss(0, 1)
                z += 0.6 * w[d_dense + k] * v
                feats[d_dense + k + 1] = v + offset
        y = 1 if r.random() < 1 / (1 + math.exp(-z)) else -1
        rows.append((y, feats))
    return rows, d_dense + d_sparse


def write(path, rows, shift=None):
    with open(path, "w") as f:
        for y, feats in rows:
            if shift is None:
                items = sorted(feats.items())
            else:
                items = [(j, feats.get(j, 0.0) - shift[j]) for j in sorted(shift)]
            f.write(("+1" if y > 0 else "-1") + " " +
                    " ".join("%d:%.10g" % (j, v) for j, v in items if v != 0) + "\n")


def cpu_run(cmd):
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    return (after.ru_utime - before.ru_utime) + (after.ru_stime - before.ru_stime)


def probs(path):
    lines = open(path).read().split("\n")
    col = lines[0].split().index("1")
    return [float(l.split()[col]) for l in lines[1:] if l.strip()]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rows", type=int, default=20000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--offset", type=float, default=50.0)
    ap.add_argument("--solvers", default="0,6")
    a = ap.parse_args()
    rows, d = make_rows(a.rows, a.seed, a.offset)
    mean = {j: sum(f.get(j, 0.0) for _, f in rows) / len(rows) for j in range(1, d + 1)}
    rate = sum(1 for y, _ in rows if y > 0) / len(rows)
    train, predict = os.path.join(ROOT, "train"), os.path.join(ROOT, "predict")
    bad = 0
    with tempfile.TemporaryDirectory() as td:
        raw, cen = os.path.join(td, "raw"), os.path.join(td, "cen")
        write(raw, rows)
        write(cen, rows, mean)
        print("rows=%d features=%d positive_rate=%.4f offset=%g" % (len(rows), d, rate, a.offset))
        for s in a.solvers.split(","):
            out = {}
            for tag, data in (("raw", raw), ("centered", cen)):
                model, pred = data + ".m" + s, data + ".p" + s
                t = cpu_run([train, "-q", "-s", s, "-R", "-B", "1", data, model])
                subprocess.run([predict, "-b", "1", data, model, pred], check=True, stdout=subprocess.DEVNULL)
                out[tag] = (probs(pred), t)
            p_raw, t_raw = out["raw"]
            p_cen, t_cen = out["centered"]
            gap = max(abs(x - y) for x, y in zip(p_raw, p_cen))
            print("-s %s  max|p_raw-p_centered|=%.3e  mean_p_raw=%.4f  cpu_raw=%.2fs  cpu_centered=%.2fs"
                  % (s, gap, sum(p_raw) / len(p_raw), t_raw, t_cen))
            if gap > 1e-2:
                bad += 1
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
