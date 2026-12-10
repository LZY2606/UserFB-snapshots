#!/usr/bin/env python3
"""Generate the wider set of structures used for correctness/perf checks.

Covers single vacancies in cubic/tetragonal/hexagonal/monoclinic supercells,
substitutional and noisy cells, plus tolerance-boundary and near-overlap edge
cases.
"""
import math
import os
import random

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "cells2")

# Conventional-cell prototypes: (lattice rows, [(type, frac xyz), ...])
FCC_CU = ([[3.61, 0, 0], [0, 3.61, 0], [0, 0, 3.61]],
          [(1, (0, 0, 0)), (1, (0, .5, .5)), (1, (.5, 0, .5)),
           (1, (.5, .5, 0))])
ROCKSALT = ([[5.64, 0, 0], [0, 5.64, 0], [0, 0, 5.64]],
            [(1, (0, 0, 0)), (1, (0, .5, .5)), (1, (.5, 0, .5)),
             (1, (.5, .5, 0)), (2, (.5, .5, .5)), (2, (.5, 0, 0)),
             (2, (0, .5, 0)), (2, (0, 0, .5))])
# Simple tetragonal primitive, one atom.
TETRA = ([[4.0, 0, 0], [0, 4.0, 0], [0, 0, 5.2]], [(1, (0, 0, 0))])
# Hexagonal primitive (a=b, gamma=120 deg), one atom.
HEX = ([[3.0, 0, 0],
        [-1.5, 3.0 * math.sqrt(3) / 2, 0],
        [0, 0, 4.8]], [(1, (0, 0, 0))])
# Monoclinic primitive (beta ~ 105 deg), one atom.
MONO = ([[4.2, 0, 0],
         [0, 4.8, 0],
         [0.8, 0, 5.5]], [(1, (0, 0, 0))])


def supercell(proto, n):
    lat0, basis = proto
    # Replicate lattice n times along each row vector.
    lat = [[v * n for v in row] for row in lat0]
    atoms = []
    for i in range(n):
        for j in range(n):
            for k in range(n):
                for t, (x, y, z) in basis:
                    atoms.append([t, (x + i) / n, (y + j) / n, (z + k) / n])
    return lat, atoms


def write(name, lat, atoms, symprec):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, name), "w") as fp:
        fp.write("%g\n" % symprec)
        for row in lat:
            fp.write("%.12f %.12f %.12f\n" % tuple(row))
        fp.write("%d\n" % len(atoms))
        for t, x, y, z in atoms:
            fp.write("%d %.15f %.15f %.15f\n" % (t, x, y, z))


def main():
    rng = random.Random(11)
    symprec = 1e-3

    # Single vacancies across lattice families.
    for proto, n, tag in ((FCC_CU, 5, "cu5"), (FCC_CU, 7, "cu7"),
                         (ROCKSALT, 6, "nacl6"), (TETRA, 8, "tetra8"),
                         (HEX, 7, "hex7"), (MONO, 6, "mono6")):
        lat, atoms = supercell(proto, n)
        # Remove an interior atom rather than a corner when possible.
        del atoms[min(len(atoms) - 1, len(atoms) // 2 + 3)]
        write("%s_vac.cell" % tag, lat, atoms, symprec)

    # Substitution in a 6x6x6 rocksalt cell.
    lat, atoms = supercell(ROCKSALT, 6)
    atoms[len(atoms) // 2][0] = 3
    write("nacl6_subst.cell", lat, atoms, symprec)

    # Sub-tolerance noise (every displacement well below symprec): symmetry
    # must be retained.
    lat, atoms = supercell(ROCKSALT, 5)
    for at in atoms:
        for d in range(1, 4):
            at[d] += rng.gauss(0.0, 0.0003) / lat[0][0]
    write("nacl5_subtol.cell", lat, atoms, symprec)

    # Thermal noise around 0.02 A on a monoclinic supercell.
    lat, atoms = supercell(MONO, 8)
    scale = max(math.sqrt(sum(v * v for v in row)) for row in lat)
    for at in atoms:
        for d in range(1, 4):
            at[d] += rng.gauss(0.0, 0.02) / scale
    write("mono8_thermal.cell", lat, atoms, symprec)

    # Boundary displacements: one atom shifted by just under / just over
    # symprec along a Cartesian direction in an otherwise perfect fcc cell.
    for frac, tag in ((0.9, "under"), (1.1, "over")):
        lat, atoms = supercell(FCC_CU, 4)
        L = lat[0][0]
        atoms[0][1] += frac * symprec / L
        write("cu4_bound_%s.cell" % tag, lat, atoms, symprec)

    # Two same-type atoms closer than symprec: must keep returning the
    # SPGERR_ATOMS_TOO_CLOSE error.
    lat, atoms = supercell(FCC_CU, 4)
    L = lat[0][0]
    atoms[1][1] = atoms[0][1] + 0.5 * symprec / L
    write("cu4_tooclose.cell", lat, atoms, symprec)


if __name__ == "__main__":
    main()
