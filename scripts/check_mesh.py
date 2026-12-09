"""Exact validation of a dumped triangulation (all arithmetic on exact integers)."""
import struct
from fractions import Fraction

NONE = 2**64 - 1


def load(path):
    b = open(path, 'rb').read()
    m = struct.unpack_from('<Q', b, 0)[0]
    c = struct.unpack_from('<%dd' % m, b, 8)
    o = 8 + 8 * m
    t = struct.unpack_from('<Q', b, o)[0]
    o += 8
    if t == NONE:
        return c, None
    T = struct.unpack_from('<%dQ' % t, b, o); o += 8 * t
    H = struct.unpack_from('<%dQ' % t, b, o); o += 8 * t
    hn = struct.unpack_from('<Q', b, o)[0]; o += 8
    hx = struct.unpack_from('<%dQ' % hn, b, o); o += 8 * hn
    hp = struct.unpack_from('<%dQ' % hn, b, o); o += 8 * hn
    ht = struct.unpack_from('<%dQ' % hn, b, o); o += 8 * hn
    hs = struct.unpack_from('<Q', b, o)[0]; o += 8
    area = struct.unpack_from('<d', b, o)[0]
    return c, dict(T=T, H=H, hx=hx, hp=hp, ht=ht, hs=hs, area=area)


def to_int(c):
    fr = [Fraction(x) for x in c]
    k = max(f.denominator.bit_length() - 1 for f in fr)
    return [int(f * (1 << k)) for f in fr], k


def check(c, d):
    if d is None:
        return 'constructor threw'
    ci, k = to_int(c)
    n = len(c) // 2
    X, Y = ci[0::2], ci[1::2]
    T, H = d['T'], d['H']
    if len(T) % 3 or len(H) != len(T):
        return 'triangles/halfedges size mismatch'
    m = len(T) // 3
    if m == 0:
        return 'no triangles'
    sg = 0
    area = 0
    for t in range(m):
        a, b, e = T[3 * t:3 * t + 3]
        if a >= n or b >= n or e >= n:
            return 'vertex index out of range'
        o = (X[b] - X[a]) * (Y[e] - Y[a]) - (Y[b] - Y[a]) * (X[e] - X[a])
        if o == 0:
            return 'zero-area triangle %d' % t
        s = 1 if o > 0 else -1
        if not sg:
            sg = s
        elif s != sg:
            return 'inconsistent triangle orientation %d' % t
        area += abs(o)
    nxt = lambda e: e - 2 if e % 3 == 2 else e + 1
    boundary = {}
    for e, f in enumerate(H):
        if f == NONE:
            boundary[T[e]] = e
            continue
        if f >= len(H) or H[f] != e:
            return 'halfedge not symmetric at %d' % e
        if T[e] != T[nxt(f)] or T[nxt(e)] != T[f]:
            return 'halfedge vertices disagree at %d' % e
    pts = sorted(set(zip(X, Y)))
    cr = lambda o, a, b: (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lo, up = [], []
    for p in pts:
        while len(lo) >= 2 and cr(lo[-2], lo[-1], p) <= 0:
            lo.pop()
        lo.append(p)
    for p in reversed(pts):
        while len(up) >= 2 and cr(up[-2], up[-1], p) <= 0:
            up.pop()
        up.append(p)
    h = lo[:-1] + up[:-1]
    ha = abs(sum(h[i][0] * h[(i + 1) % len(h)][1] - h[(i + 1) % len(h)][0] * h[i][1] for i in range(len(h))))
    if ha != area:
        return 'triangles do not tile the convex hull (gap or overlap)'
    used = set((X[v], Y[v]) for v in T)
    if len(used) != len(pts):
        return '%d distinct input points missing from the mesh' % (len(pts) - len(used))
    # hull members must describe the boundary of the mesh
    hx, hp, ht, hs = d['hx'], d['hp'], d['ht'], d['hs']
    if hs >= n:
        return 'hull_start out of range'
    v = hs
    seen = 0
    while True:
        if v not in boundary:
            return 'hull cycle visits a vertex with no boundary edge'
        e = boundary[v]
        if hx[v] != T[nxt(e)]:
            return 'hull_next disagrees with mesh boundary'
        if hp[hx[v]] != v:
            return 'hull_prev is not the inverse of hull_next'
        if ht[v] != e:
            return 'hull_tri does not point at the boundary halfedge'
        seen += 1
        v = hx[v]
        if v == hs or seen > len(boundary):
            break
    if v != hs or seen != len(boundary):
        return 'hull cycle does not cover the boundary'
    exact_area = Fraction(ha, 1 << (2 * k))
    if exact_area == 0 or abs(Fraction(d['area']) - exact_area) > exact_area * Fraction(1, 10**9):
        return 'get_hull_area mismatch'
    bad = 0
    for e, f in enumerate(H):
        if f == NONE or f < e:
            continue
        t = e // 3
        a, b, q = T[3 * t:3 * t + 3]
        p = T[f + 2 if f % 3 == 0 else f - 1]
        adx, ady = X[a] - X[p], Y[a] - Y[p]
        bdx, bdy = X[b] - X[p], Y[b] - Y[p]
        cdx, cdy = X[q] - X[p], Y[q] - Y[p]
        det = ((adx * adx + ady * ady) * (bdx * cdy - bdy * cdx)
               - (bdx * bdx + bdy * bdy) * (adx * cdy - ady * cdx)
               + (cdx * cdx + cdy * cdy) * (adx * bdy - ady * bdx))
        if det * sg > 0:
            bad += 1
    if bad:
        return '%d edges violate the empty-circumcircle property' % bad
    return 'ok'


if __name__ == '__main__':
    import sys
    for p in sys.argv[1:]:
        c, d = load(p)
        print(p, check(c, d))
