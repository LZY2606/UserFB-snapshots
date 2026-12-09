#!/usr/bin/env python3
"""Write a few gzip files shaped like our uploads (log text mixed with
already-compressed chunks) into the given directory."""
import gzip, os, random, sys

out = sys.argv[1]
rng = random.Random(20261209)
words = 'GET POST /api/v2/items user session cache miss hit ok 200 404 503 latency_ms trace span'.split()
for i in range(3):
    parts, total = [], 0
    while total < 1000000:
        k = rng.randint(16000, 80000)
        if rng.random() < 0.5:
            parts.append(rng.randbytes(k))
        else:
            lines = []
            while sum(map(len, lines)) < k:
                lines.append(('%d %s\n' % (rng.randint(0, 10 ** 9), ' '.join(rng.choice(words) for _ in range(rng.randint(4, 12))))).encode())
            parts.append(b''.join(lines)[:k])
        total += k
    with open(os.path.join(out, 'upload_%d.gz' % i), 'wb') as f:
        f.write(gzip.compress(b''.join(parts), 6, mtime=0))
