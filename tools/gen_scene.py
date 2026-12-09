#!/usr/bin/env python3
"""Generate a synthetic CAD-style OBJ scene (plus scene.mtl) for load benchmarks.

usage: gen_scene.py OUT.obj [--verts N] [--faces N] [--single-group] [--crlf] [--seed S]
"""
import argparse, os, random


def gen(path, nverts, nfaces, seed=1, mtl_every=40, group_every=20000, crlf=False, ngon_max=8):
    r = random.Random(seed)
    nl = "\r\n" if crlf else "\n"
    out = []
    w = out.append
    w("# generated" + nl)
    w("mtllib scene.mtl" + nl)
    nmat = 24
    vcount = 0
    faces_done = 0
    fmts = ["%.6f", "%.4f", "%.7g", "%.3e", "%.9f"]

    def emit_verts(k):
        nonlocal vcount
        for _ in range(k):
            f = fmts[r.randrange(len(fmts))]
            w("v " + " ".join(f % (r.uniform(-500, 500)) for _ in range(3)) + (" " if r.random() < 0.1 else "") + nl)
            w("vt %.6f %.6f%s" % (r.random(), r.random(), nl))
            w("vn %.6f %.6f %.6f%s" % (r.uniform(-1, 1), r.uniform(-1, 1), r.uniform(-1, 1), nl))
            vcount += 1

    emit_verts(min(nverts, 2000))
    g = 0
    while faces_done < nfaces:
        if faces_done % group_every == 0:
            w("g part_%d sub%d%s" % (g, g % 7, nl))
            g += 1
        if faces_done % mtl_every == 0:
            w("usemtl mat_%d%s" % (r.randrange(nmat), nl))
        if vcount < nverts and r.random() < 0.6:
            emit_verts(r.randint(1, 4))
        p = r.random()
        if p < 0.55:
            n = 3
        elif p < 0.92:
            n = 4
        else:
            n = r.randint(5, ngon_max)
        neg = r.random() < 0.3
        base = r.randrange(max(1, vcount - n))
        idx = []
        for k in range(n):
            vi = base + k + 1
            if neg:
                s = "%d/%d/%d" % (vi - vcount - 1, vi - vcount - 1, vi - vcount - 1)
            else:
                s = "%d/%d/%d" % (vi, vi, vi)
            idx.append(s)
        w("f " + " ".join(idx) + (" \t" if r.random() < 0.05 else "") + nl)
        faces_done += 1
    with open(path, "w", newline="") as fh:
        fh.write("".join(out))
    with open(os.path.join(os.path.dirname(os.path.abspath(path)), "scene.mtl"), "w") as fh:
        for i in range(nmat):
            fh.write("newmtl mat_%d\nKd %.3f %.3f %.3f\nNs 10\n\n" % (i, r.random(), r.random(), r.random()))


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--verts", type=int, default=600000)
    ap.add_argument("--faces", type=int, default=1500000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--single-group", action="store_true", help="one group, one material (scanner style)")
    ap.add_argument("--crlf", action="store_true")
    a = ap.parse_args()
    big = 10 ** 12
    gen(a.out, a.verts, a.faces, seed=a.seed,
        mtl_every=big if a.single_group else 40,
        group_every=big if a.single_group else 20000, crlf=a.crlf)
