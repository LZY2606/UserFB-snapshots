#!/usr/bin/env python3
"""Compare a solution vector written by a MINIFE_DEBUG build (x.vec.1.0)
against a reference field file with the same "index value" layout."""
import sys

def read(path):
    with open(path) as f:
        n = int(f.readline())
        v = [0.0] * n
        for line in f:
            parts = line.split()
            if len(parts) == 2:
                v[int(parts[0])] = float(parts[1])
    return v

ref, got = read(sys.argv[1]), read(sys.argv[2])
if len(ref) != len(got):
    print("size mismatch: %d vs %d" % (len(ref), len(got)))
    sys.exit(1)
scale = max(abs(a) for a in ref)
worst, at = 0.0, 0
for i, (a, b) in enumerate(zip(ref, got)):
    if abs(a - b) > worst:
        worst, at = abs(a - b), i
print("max |x - ref| = %.3e (relative to max|ref| %.3e) at row %d: ref %.6g got %.6g"
      % (worst, worst / scale, at, ref[at], got[at]))
