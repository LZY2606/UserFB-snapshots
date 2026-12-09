#!/usr/bin/env python3
"""Write the sample supercells used by run.sh into cells/.

Every cell is a conventional cell repeated n x n x n times; the variants add a
point defect or random displacements like a frame from an MD run.
"""
import os
import random

HERE = os.path.dirname(os.path.abspath(__file__))

ROCKSALT = (5.64, [(1, (0, 0, 0)), (1, (0, .5, .5)), (1, (.5, 0, .5)), (1, (.5, .5, 0)),
                   (2, (.5, .5, .5)), (2, (.5, 0, 0)), (2, (0, .5, 0)), (2, (0, 0, .5))])
FCC_CU = (3.61, [(1, (0, 0, 0)), (1, (0, .5, .5)), (1, (.5, 0, .5)), (1, (.5, .5, 0))])
DIAMOND = (5.43, [(1, (0, 0, 0)), (1, (0, .5, .5)), (1, (.5, 0, .5)), (1, (.5, .5, 0)),
                  (1, (.25, .25, .25)), (1, (.25, .75, .75)), (1, (.75, .25, .75)),
                  (1, (.75, .75, .25))])


def supercell(proto, n):
    a, basis = proto
    atoms = []
    for i in range(n):
        for j in range(n):
            for k in range(n):
                for t, (x, y, z) in basis:
                    atoms.append([t, (x + i) / n, (y + j) / n, (z + k) / n])
    lattice = [[a * n, 0, 0], [0, a * n, 0], [0, 0, a * n]]
    return lattice, atoms


def write(name, lattice, atoms, symprec):
    os.makedirs(os.path.join(HERE, "cells"), exist_ok=True)
    with open(os.path.join(HERE, "cells", name), "w") as fp:
        fp.write("%g\n" % symprec)
        for row in lattice:
            fp.write("%.12f %.12f %.12f\n" % tuple(row))
        fp.write("%d\n" % len(atoms))
        for t, x, y, z in atoms:
            fp.write("%d %.15f %.15f %.15f\n" % (t, x, y, z))


def main():
    rng = random.Random(7)
    symprec = 1e-3

    lat, atoms = supercell(ROCKSALT, 6)
    atoms[0][0] = 3
    write("nacl_6_subst.cell", lat, atoms, symprec)

    lat, atoms = supercell(ROCKSALT, 6)
    L = lat[0][0]
    for at in atoms:
        for d in range(1, 4):
            at[d] += rng.gauss(0.0, 0.02) / L
    write("nacl_6_thermal.cell", lat, atoms, symprec)

    lat, atoms = supercell(DIAMOND, 6)
    write("si_6_perfect.cell", lat, atoms, symprec)

    lat, atoms = supercell(FCC_CU, 5)
    del atoms[0]
    write("cu_5_vacancy.cell", lat, atoms, symprec)


if __name__ == "__main__":
    main()
