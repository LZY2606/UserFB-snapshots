#!/usr/bin/env python3
"""Write damaged copies of an LZSA stream (cut short, single bit flipped, one byte
rewritten, frame length nudged) for regression runs: the decoder should answer
each of them with an error code, or with the same bytes on both decode paths.

usage: damage.py <in.lzsa> <outdir> [--count N] [--seed N]
"""
import argparse, os, random

ap = argparse.ArgumentParser()
ap.add_argument('src'); ap.add_argument('outdir')
ap.add_argument('--count', type=int, default=40); ap.add_argument('--seed', type=int, default=1)
a = ap.parse_args()
r = random.Random(a.seed)
s = open(a.src, 'rb').read()
fr, pos = [], 3
while pos + 3 <= len(s):
    n = s[pos] | s[pos + 1] << 8 | (s[pos + 2] & 0x7f) << 16
    fr.append(pos)
    if n == 0: break
    pos += 3 + n
os.makedirs(a.outdir, exist_ok=True)
for i in range(a.count):
    m = bytearray(s); kind = ('cut', 'flip', 'byte', 'len')[i % 4]
    if kind == 'cut': m = m[:r.randint(4, len(m) - 4)]
    elif kind == 'flip': j = r.randrange(3, len(m)); m[j] ^= 1 << r.randrange(8)
    elif kind == 'byte': m[r.randrange(3, len(m))] = r.randrange(256)
    else:
        f = r.choice(fr[:-1]); n = (m[f] | m[f + 1] << 8) + r.choice([-2, -1, 1, 3])
        m[f] = n & 0xff; m[f + 1] = (n >> 8) & 0xff
    open(os.path.join(a.outdir, 'd%02d_%s.lzsa' % (i, kind)), 'wb').write(bytes(m))
