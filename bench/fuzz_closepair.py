#!/usr/bin/env python3
"""Stress structures with deliberately close same-type atom pairs, which
exercise the ambiguous (non-uniqueness-certain) grid path and the qsort
fallback. Datasets must still match the baseline byte-for-byte.
"""
import math
import os
import random
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(os.environ["TMPDIR"], "close_cells")
os.makedirs(OUT, exist_ok=True)

FCC = ([[3.61, 0, 0], [0, 3.61, 0], [0, 0, 3.61]],
       [(1, (0, 0, 0)), (1, (0, .5, .5)), (1, (.5, 0, .5)),
        (1, (.5, .5, 0))])


def supercell(proto, n):
    lat0, basis = proto
    lat = [[v * n for v in row] for row in lat0]
    atoms = []
    for i in range(n):
        for j in range(n):
            for k in range(n):
                for t, (x, y, z) in basis:
                    atoms.append([t, (x + i) / n, (y + j) / n, (z + k) / n])
    return lat, atoms


def main():
    rng = random.Random(77)
    base = os.path.join(HERE, "build_base", "spgdump")
    opt = os.path.join(HERE, "build_opt", "spgdump_opt")
    fails = 0
    count = int(sys.argv[1]) if len(sys.argv) > 1 else 40
    for idx in range(count):
        n = rng.choice([3, 4, 5])
        lat, atoms = supercell(FCC, n)
        L = lat[0][0]
        symprec = rng.choice([1e-3, 2e-3, 5e-4])
        # Inject a same-type pair separated by a fraction of symprec.
        a0, a1 = rng.sample(range(len(atoms)), 2)
        # Make them same type first.
        atoms[a1][0] = atoms[a0][0]
        shift = rng.choice([0.1, 0.5, 0.9, 1.0, 1.05, 1.5, 1.9]) * symprec / L
        axis = rng.randrange(1, 4)
        atoms[a1][axis] = atoms[a0][axis] + shift
        # Sometimes add mild noise too.
        if rng.random() < 0.5:
            for at in atoms:
                for d in range(1, 4):
                    at[d] += rng.gauss(0, 0.0004) / L
        path = os.path.join(OUT, "c%04d.cell" % idx)
        with open(path, "w") as fp:
            fp.write("%g\n" % symprec)
            for row in lat:
                fp.write("%.12f %.12f %.12f\n" % tuple(row))
            fp.write("%d\n" % len(atoms))
            for t, x, y, z in atoms:
                fp.write("%d %.15f %.15f %.15f\n" % (t, x, y, z))
        b = subprocess.run([base, path], capture_output=True, text=True)
        o = subprocess.run([opt, path], capture_output=True, text=True)
        if b.stdout != o.stdout or b.returncode != o.returncode:
            fails += 1
            print("MISMATCH", path, "shift=", shift)
            if fails >= 3:
                break
    print("close-pair checked=%d mismatches=%d" % (count, fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
