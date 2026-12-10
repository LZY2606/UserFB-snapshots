#!/usr/bin/env python3
"""Generate many randomized supercells (varied lattices, defects, noise) and
check the optimized library returns byte-identical datasets to the baseline.
"""
import math
import os
import random
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(os.environ["TMPDIR"], "fuzz_cells")
os.makedirs(OUT, exist_ok=True)

BASIS_SETS = [
    [(1, (0, 0, 0))],
    [(1, (0, 0, 0)), (1, (0.5, 0.5, 0.5))],
    [(1, (0, 0, 0)), (2, (0.5, 0.5, 0.5))],
    [(1, (0, 0, 0)), (1, (0, 0.5, 0.5)), (1, (0.5, 0, 0.5)),
     (1, (0.5, 0.5, 0)), (2, (0.5, 0.5, 0.5)), (2, (0.5, 0, 0)),
     (2, (0, 0.5, 0)), (2, (0, 0, 0.5))],
]


def random_lattice(rng, kind):
    a = rng.uniform(3.0, 6.0)
    if kind == "cubic":
        return [[a, 0, 0], [0, a, 0], [0, 0, a]]
    if kind == "tetra":
        c = rng.uniform(3.0, 7.0)
        return [[a, 0, 0], [0, a, 0], [0, 0, c]]
    if kind == "hex":
        c = rng.uniform(3.0, 7.0)
        return [[a, 0, 0], [-a / 2, a * math.sqrt(3) / 2, 0], [0, 0, c]]
    if kind == "mono":
        b = rng.uniform(3.0, 6.0)
        c = rng.uniform(3.0, 6.0)
        beta = math.radians(rng.uniform(95, 115))
        return [[a, 0, 0], [0, b, 0],
                [c * math.cos(beta), 0, c * math.sin(beta)]]
    # Generic triclinic-ish but well conditioned.
    b = rng.uniform(3.0, 6.0)
    c = rng.uniform(3.0, 6.0)
    return [[a, 0, 0], [rng.uniform(-0.5, 0.5), b, 0],
            [rng.uniform(-0.5, 0.5), rng.uniform(-0.5, 0.5), c]]


def make_cell(rng, idx):
    kind = rng.choice(["cubic", "tetra", "hex", "mono", "tri"])
    n = rng.choice([3, 4, 5, 6])
    lat0 = random_lattice(rng, kind)
    lat = [[v * n for v in row] for row in lat0]
    basis = rng.choice(BASIS_SETS)
    atoms = []
    for i in range(n):
        for j in range(n):
            for k in range(n):
                for t, (x, y, z) in basis:
                    atoms.append([t, (x + i) / n, (y + j) / n, (z + k) / n])
    mode = rng.choice(["perfect", "vacancy", "subst", "noise", "noise",
                       "tiny", "boundary"])
    if mode == "vacancy":
        del atoms[rng.randrange(len(atoms))]
    elif mode == "subst":
        atoms[rng.randrange(len(atoms))][0] = rng.choice([3, 4])
    elif mode == "noise":
        scale = max(math.sqrt(sum(v * v for v in row)) for row in lat)
        for at in atoms:
            for d in range(1, 4):
                at[d] += rng.gauss(0, rng.uniform(0.002, 0.03)) / scale
    elif mode == "tiny":
        scale = max(math.sqrt(sum(v * v for v in row)) for row in lat)
        for at in atoms:
            for d in range(1, 4):
                at[d] += rng.gauss(0, rng.uniform(1e-5, 5e-4)) / scale
    elif mode == "boundary":
        scale = lat[0][0]
        atoms[rng.randrange(len(atoms))][1] += (
            rng.choice([0.5, 0.9, 0.99, 1.01, 1.1, 1.5]) * 1e-3 / scale)
    symprec = rng.choice([1e-3, 5e-4, 2e-3])
    path = os.path.join(OUT, "f%04d.cell" % idx)
    with open(path, "w") as fp:
        fp.write("%g\n" % symprec)
        for row in lat:
            fp.write("%.12f %.12f %.12f\n" % tuple(row))
        fp.write("%d\n" % len(atoms))
        for t, x, y, z in atoms:
            fp.write("%d %.15f %.15f %.15f\n" % (t, x, y, z))
    return path


def main():
    rng = random.Random(2026)
    count = int(sys.argv[1]) if len(sys.argv) > 1 else 60
    base = os.path.join(HERE, "build_base", "spgdump")
    opt = os.path.join(HERE, "build_opt", "spgdump_opt")
    fails = 0
    for idx in range(count):
        path = make_cell(rng, idx)
        b = subprocess.run([base, path], capture_output=True, text=True)
        o = subprocess.run([opt, path], capture_output=True, text=True)
        if b.stdout != o.stdout or b.returncode != o.returncode:
            fails += 1
            print("MISMATCH", path)
            import difflib
            for line in difflib.unified_diff(
                    b.stdout.splitlines(), o.stdout.splitlines(),
                    "base", "opt", lineterm=""):
                print(line)
            if fails >= 3:
                break
    print("checked=%d mismatches=%d" % (count, fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
