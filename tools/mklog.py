#!/usr/bin/env python3
"""Generate a synthetic shipper capture: text log lines interleaved with opaque
binary attachments (session blobs) that later lines partly echo back.

usage: mklog.py <out> [--size BYTES] [--seed N] [--blob-every N]
"""
import argparse, random

ap = argparse.ArgumentParser()
ap.add_argument('out')
ap.add_argument('--size', type=int, default=2_000_000)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--blob-every', type=int, default=40)
a = ap.parse_args()
r = random.Random(a.seed)
svcs = ['auth', 'ingest', 'billing', 'search', 'gateway', 'scheduler', 'cache']
lvls = ['INFO'] * 6 + ['WARN', 'DEBUG', 'ERROR']
words = ('request completed upstream timeout retry queued flushed segment '
         'checkpoint replica lease renewed expired client session token '
         'shard rebalance compaction latency bytes records accepted rejected').split()
buf = bytearray()
t = 1733700000.0
last_blob = b''
n = 0
while len(buf) < a.size:
    n += 1
    t += r.expovariate(40)
    if a.blob_every and n % a.blob_every == 0:
        last_blob = bytes(r.getrandbits(8) for _ in range(r.randint(380, 700)))
        buf += b'BLOB %d ' % len(last_blob) + last_blob + b'\n'
        continue
    line = '%.3f %s %s[%d] req=%08x %s' % (t, r.choice(lvls), r.choice(svcs), r.randint(1, 64),
                                           r.getrandbits(32), ' '.join(r.choice(words) for _ in range(r.randint(3, 12))))
    if last_blob and r.random() < 0.15:
        o = r.randint(0, len(last_blob) - 40)
        line += ' echo=' + last_blob[o:o + r.randint(16, 40)].hex()
        buf += line.encode() + b' raw=' + last_blob[o:o + r.randint(24, 64)] + b'\n'
    else:
        buf += line.encode() + b'\n'
open(a.out, 'wb').write(bytes(buf[:a.size]))
