#!/usr/bin/env python3
"""Build a sample log-shipper archive: one gzip member per flush, appended to one file.

usage: gen_archive.py OUT.gz [MBYTES] [SEED]
"""
import random, sys, zlib, struct

out = sys.argv[1]
total = int(float(sys.argv[2]) * 1_000_000) if len(sys.argv) > 2 else 8_000_000
r = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 7)
words = [''.join(r.choice('abcdefghijklmnopqrstuvwxyz') for _ in range(r.randint(2, 9))) for _ in range(4000)]
svc = ['gateway', 'orders', 'auth', 'search', 'payments', 'scheduler']


def member(data, level):
    c = zlib.compressobj(level, zlib.DEFLATED, -15)
    body = c.compress(data) + c.flush()
    return (b'\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03' + body +
            struct.pack('<II', zlib.crc32(data) & 0xffffffff, len(data) & 0xffffffff))


lines, size = [], 0
while size < total:
    s = '2026-12-%02d %02d:%02d:%02d %s %s\n' % (r.randint(1, 9), r.randint(0, 23), r.randint(0, 59),
                                              r.randint(0, 59), r.choice(svc),
                                              ' '.join(r.choice(words) for _ in range(r.randint(3, 15))))
    lines.append(s)
    size += len(s)
raw = ''.join(lines).encode()
with open(out, 'wb') as f:
    i = 0
    while i < len(raw):
        n = r.randint(500, 4000)          # one flush every few hundred lines at most
        f.write(member(raw[i:i + n], r.choice([1, 6, 6, 9])))
        i += n
