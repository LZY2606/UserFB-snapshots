#!/usr/bin/env python3
"""Box mesh generator writing ASCII ugrid (AFLR3 node ordering).

usage: genmesh.py out.ugrid nx ny nz [mode] [seed] [bc] [jitter]

  mode   : hex    -- nx*ny*nz hexahedra
           mixed  -- random mix of hexahedra, prism columns, cells split into
                     six pyramids around a centre node, and cells split into
                     tetrahedra (pyramids where the neighbour is not split)
  seed   : random seed for the mixed layout and the jitter (default 1)
  bc     : farfield -- every boundary face gets tag 2 (default)
           plate    -- flat plate in a channel: x=0 and x=1 faces are
                       inflow/outflow (tag 2), z=0 for 0.25 <= x <= 0.85 is a no-slip
                       wall (tag 3), all other faces are slip walls (tag 1)
  jitter : random displacement of interior lattice nodes, as a fraction of
           the cell size (default 0)

The box is [0,1] x [0,0.6] x [0,0.4].
"""
import random
import sys


def main():
    if len(sys.argv) < 5:
        print(__doc__)
        sys.exit(1)
    out = sys.argv[1]
    nx, ny, nz = map(int, sys.argv[2:5])
    mode = sys.argv[5] if len(sys.argv) > 5 else "hex"
    seed = int(sys.argv[6]) if len(sys.argv) > 6 else 1
    bc = sys.argv[7] if len(sys.argv) > 7 else "farfield"
    jit = float(sys.argv[8]) if len(sys.argv) > 8 else 0.0
    rng = random.Random(seed)
    Lx, Ly, Lz = 1.0, 0.6, 0.4
    hx, hy, hz = Lx / nx, Ly / ny, Lz / nz

    xyz = []
    gid = {}

    def node(i, j, k):
        key = (i, j, k)
        if key not in gid:
            x, y, z = i * hx, j * hy, k * hz
            if jit and 0 < i < nx and 0 < j < ny and 0 < k < nz:
                x += rng.uniform(-jit, jit) * hx
                y += rng.uniform(-jit, jit) * hy
                z += rng.uniform(-jit, jit) * hz
            xyz.append((x, y, z))
            gid[key] = len(xyz)
        return gid[key]

    def newnode(p):
        xyz.append(p)
        return len(xyz)

    ctype = {}
    prism_col = set()
    for i in range(nx):
        for j in range(ny):
            if mode == "mixed" and rng.random() < 0.25:
                prism_col.add((i, j))
    for i in range(nx):
        for j in range(ny):
            for k in range(nz):
                if (i, j) in prism_col:
                    ctype[(i, j, k)] = "P"
                elif mode == "mixed":
                    r = rng.random()
                    ctype[(i, j, k)] = "H" if r < 0.4 else ("Y" if r < 0.7 else "T")
                else:
                    ctype[(i, j, k)] = "H"

    for k in range(nz + 1):
        for j in range(ny + 1):
            for i in range(nx + 1):
                node(i, j, k)

    OFF = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0),
           (0, 0, 1), (1, 0, 1), (1, 1, 1), (0, 1, 1)]
    FACES = [((0, 3, 2, 1), (0, 0, -1)), ((4, 5, 6, 7), (0, 0, 1)),
             ((0, 1, 5, 4), (0, -1, 0)), ((1, 2, 6, 5), (1, 0, 0)),
             ((2, 3, 7, 6), (0, 1, 0)), ((3, 0, 4, 7), (-1, 0, 0))]

    def split_quad(q):
        m = q.index(min(q))
        a, b, c, d = q[m:] + q[:m]
        return [(a, b, c), (a, c, d)]

    def nbr_type(c, off):
        return ctype.get((c[0] + off[0], c[1] + off[1], c[2] + off[2]))

    def corners(c):
        return [node(c[0] + a, c[1] + b, c[2] + d) for a, b, d in OFF]

    def prism_split(c, v):
        if (c[0] + c[1]) % 2 == 0:
            return [[v[0], v[1], v[2], v[4], v[5], v[6]], [v[0], v[2], v[3], v[4], v[6], v[7]]]
        return [[v[0], v[1], v[3], v[4], v[5], v[7]], [v[1], v[2], v[3], v[5], v[6], v[7]]]

    tets, pyrs, prisms, hexes = [], [], [], []
    for c, t in sorted(ctype.items()):
        v = corners(c)
        if t == "H":
            hexes.append(v)
        elif t == "P":
            prisms.extend(prism_split(c, v))
        else:
            ctr = newnode(tuple(sum(xyz[n - 1][d] for n in v) / 8 for d in range(3)))
            for loc, off in FACES:
                q = [v[a] for a in loc]
                nt = nbr_type(c, off)
                if t == "T" and (nt == "T" or nt is None):
                    for tri in split_quad(q):
                        tets.append([tri[0], tri[1], tri[2], ctr])
                else:
                    pyrs.append(q + [ctr])

    tris, quads, ttag, qtag = [], [], [], []
    for c in sorted(ctype):
        t = ctype[c]
        v = corners(c)
        for loc, off in FACES:
            if nbr_type(c, off) is not None:
                continue
            tag = 2
            if bc == "plate" and off[0] == 0:
                tag = 3 if (off[2] < 0 and 0.25 <= (c[0] + 0.5) * hx <= 0.85) else 1
            q = [v[a] for a in loc]
            if t == "T":
                tr = split_quad(q)
            elif t == "P" and off[2] != 0:
                pr = prism_split(c, v)
                tr = [tuple(p[:3]) for p in pr] if off[2] < 0 else [tuple(p[3:]) for p in pr]
            else:
                quads.append(q)
                qtag.append(tag)
                continue
            tris.extend(tr)
            ttag.extend([tag] * len(tr))

    def pyr_to_ugrid(p):
        # reader maps ugrid node k to our local node trans[k]
        trans = [0, 3, 4, 1, 2]
        return [p[trans[k]] for k in range(5)]

    with open(out, "w") as f:
        f.write("%d %d %d %d %d %d %d\n" % (len(xyz), len(tris), len(quads), len(tets),
                                            len(pyrs), len(prisms), len(hexes)))
        for p in xyz:
            f.write("%.16E %.16E %.16E\n" % p)
        for t in tris:
            f.write("%d %d %d\n" % tuple(t))
        for q in quads:
            f.write("%d %d %d %d\n" % tuple(q))
        for t in ttag + qtag:
            f.write("%d\n" % t)
        for t in tets:
            f.write("%d %d %d %d\n" % tuple(t))
        for p in pyrs:
            f.write("%d %d %d %d %d\n" % tuple(pyr_to_ugrid(p)))
        for p in prisms:
            f.write("%d %d %d %d %d %d\n" % tuple(p))
        for h in hexes:
            f.write("%d %d %d %d %d %d %d %d\n" % tuple(h))
    print("%s: nodes %d, tri %d, quad %d, tet %d, pyramid %d, prism %d, hex %d"
          % (out, len(xyz), len(tris), len(quads), len(tets), len(pyrs), len(prisms), len(hexes)),
          file=sys.stderr)


if __name__ == "__main__":
    main()
