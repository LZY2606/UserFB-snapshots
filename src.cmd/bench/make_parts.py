"""Generate two sample meshes like the ones coming out of our pipeline.

  washer.obj : thin turned part exported from CAD, end faces triangulated as fans
  scan.obj   : textured scan of an organic body (v/vt/vn faces)
"""
import math, random, sys, os


def washer(path, n=16000, rings=6, thick=0.002):
    V, F = [], []
    for r in range(rings + 1):
        z = r / rings * thick
        for i in range(n):
            a = 2 * math.pi * i / n
            V.append((math.cos(a), math.sin(a), z))
    vid = lambda r, i: r * n + (i % n) + 1
    for r in range(rings):
        for i in range(n):
            a, b, c, d = vid(r, i), vid(r, i + 1), vid(r + 1, i + 1), vid(r + 1, i)
            F.append((a, b, c)); F.append((a, c, d))
    V.append((0.0, 0.0, 0.0)); cb = len(V)
    V.append((0.0, 0.0, thick)); ct = len(V)
    for i in range(n):
        F.append((cb, vid(0, i + 1), vid(0, i)))
        F.append((ct, vid(rings, i), vid(rings, i + 1)))
    with open(path, 'w') as f:
        for v in V:
            f.write('v %.6f %.6f %.6f\n' % v)
        for t in F:
            f.write('f %d %d %d\n' % t)


def scan(path, nu=360, nv=200, seed=1):
    rnd = random.Random(seed)
    V, F = [], []
    for j in range(1, nv):
        th = math.pi * j / nv
        for i in range(nu):
            ph = 2 * math.pi * i / nu
            r = 1 + rnd.uniform(-0.002, 0.002)
            V.append((r * math.sin(th) * math.cos(ph), r * math.sin(th) * math.sin(ph), r * math.cos(th)))
    vid = lambda j, i: (j - 1) * nu + (i % nu) + 1
    V.append((0.0, 0.0, 1.0)); top = len(V)
    V.append((0.0, 0.0, -1.0)); bot = len(V)
    for i in range(nu):
        F.append((top, vid(1, i), vid(1, i + 1)))
    for j in range(1, nv - 1):
        for i in range(nu):
            a, b, c, d = vid(j, i), vid(j, i + 1), vid(j + 1, i + 1), vid(j + 1, i)
            F.append((a, d, c)); F.append((a, c, b))
    for i in range(nu):
        F.append((bot, vid(nv - 1, i + 1), vid(nv - 1, i)))
    with open(path, 'w') as f:
        for v in V:
            f.write('v %.6f %.6f %.6f\n' % v)
        for v in V:
            f.write('vt %.5f %.5f\n' % (0.5 + 0.5 * v[0], 0.5 + 0.5 * v[1]))
        for v in V:
            f.write('vn %.4f %.4f %.4f\n' % v)
        for t in F:
            f.write('f %d/%d/%d %d/%d/%d %d/%d/%d\n' % (t[0], t[0], t[0], t[1], t[1], t[1], t[2], t[2], t[2]))


if __name__ == '__main__':
    out = sys.argv[1] if len(sys.argv) > 1 else '.'
    os.makedirs(out, exist_ok=True)
    washer(os.path.join(out, 'washer.obj'))
    scan(os.path.join(out, 'scan.obj'))
