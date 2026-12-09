#!/usr/bin/env python3
"""Synthetic scoring data with a known per-row posterior.

Each class is a unit-variance Gaussian blob, so the true class posterior of
every row is known exactly; it is written next to the libsvm file as
<out>.truth (one line per row, probabilities in class-label order).
"""
import argparse
import math
import random


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--n', type=int, default=3000)
    ap.add_argument('--dim', type=int, default=20)
    ap.add_argument('--classes', type=int, default=2)
    ap.add_argument('--sep', type=float, default=1.2,
                    help='distance between neighbouring class centres')
    ap.add_argument('--prior', type=float, default=None,
                    help='share of the first class (two-class data only)')
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()

    rnd = random.Random(a.seed)
    k = a.classes
    labels = [1, -1] if k == 2 else list(range(1, k + 1))
    # class centres: spread over the first min(k, dim) axes
    centres = []
    for c in range(k):
        m = [0.0] * a.dim
        if k == 2:
            m[0] = a.sep / 2 if c == 0 else -a.sep / 2
        else:
            ang = 2 * math.pi * c / k
            r = a.sep / (2 * math.sin(math.pi / k))
            m[0] = r * math.cos(ang)
            m[1 % a.dim] = r * math.sin(ang)
        centres.append(m)
    if k == 2 and a.prior is not None:
        pri = [a.prior, 1 - a.prior]
    else:
        pri = [1.0 / k] * k
    lp = [math.log(p) for p in pri]

    with open(a.out, 'w') as f, open(a.out + '.truth', 'w') as g:
        for _ in range(a.n):
            u = rnd.random()
            c = 0
            while c < k - 1 and u > sum(pri[:c + 1]):
                c += 1
            x = [rnd.gauss(0, 1) + centres[c][j] for j in range(a.dim)]
            s = [lp[q] - 0.5 * sum((x[j] - centres[q][j]) ** 2 for j in range(a.dim)) for q in range(k)]
            mx = max(s)
            e = [math.exp(v - mx) for v in s]
            z = sum(e)
            f.write('%d ' % labels[c] + ' '.join('%d:%.6g' % (j + 1, x[j]) for j in range(a.dim)) + '\n')
            g.write(' '.join('%d:%.6f' % (labels[q], e[q] / z) for q in range(k)) + '\n')


if __name__ == '__main__':
    main()
