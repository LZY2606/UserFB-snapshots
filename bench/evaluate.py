#!/usr/bin/env python3
"""Compare `svm-predict -b 1` output with the known posterior of each row."""
import sys


def main():
    out, truth = sys.argv[1], sys.argv[2]
    lines = open(out).read().split('\n')
    head = lines[0].split()
    labs = [int(v) for v in head[1:]]
    rows = [l.split() for l in lines[1:] if l.strip()]
    tru = []
    for l in open(truth):
        d = {}
        for t in l.split():
            a, b = t.split(':')
            d[int(a)] = float(b)
        tru.append(d)
    n = len(rows)
    err = 0.0
    mean_p = {c: 0.0 for c in labs}
    mean_t = {c: 0.0 for c in labs}
    for r, t in zip(rows, tru):
        p = [float(v) for v in r[1:]]
        for c, pv in zip(labs, p):
            err += abs(pv - t[c])
            mean_p[c] += pv
            mean_t[c] += t[c]
    err /= n * len(labs)
    parts = ' '.join('class %d: avg prob %.3f vs %.3f' % (c, mean_p[c] / n, mean_t[c] / n) for c in labs)
    print('rows %d  mean |p - p_true| = %.4f  (%s)' % (n, err, parts))


if __name__ == '__main__':
    main()
