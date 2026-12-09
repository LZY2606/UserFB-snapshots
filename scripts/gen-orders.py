#!/usr/bin/env python3
"""Generate a synthetic order log and SKU catalog for join benchmarks.

usage: gen-orders.py OUTDIR [ORDERS] [SKUS]
"""
import csv, os, random, sys

out = sys.argv[1]
norders = int(sys.argv[2]) if len(sys.argv) > 2 else 1500000
nskus = int(sys.argv[3]) if len(sys.argv) > 3 else 400000
r = random.Random(20261209)
os.makedirs(out, exist_ok=True)
places = ['Beijing', 'Shanghai', 'Zürich', 'São Paulo', 'New York, NY', '東京', 'Köln']
sku = lambda i: 'SKU-%07d' % i

with open(os.path.join(out, 'skus.csv'), 'w', newline='', encoding='utf-8') as f:
    w = csv.writer(f)
    w.writerow(['sku', 'vendor', 'price', 'note'])
    for i in range(nskus):
        k = sku(i) if r.random() > 0.01 else ''
        note = '' if r.random() < 0.9 else 'repack, "B" grade\nsee ticket %d' % i
        for _ in range(2 if r.random() < 0.04 else 1):
            w.writerow([k, 'v%03d' % r.randrange(500), '%.2f' % (r.random() * 900), note])

with open(os.path.join(out, 'orders.csv'), 'w', newline='', encoding='utf-8') as f:
    w = csv.writer(f)
    w.writerow(['ts', 'user', 'sku', 'qty', 'ship_to'])
    for i in range(norders):
        if r.random() < 0.5:
            k = sku(int(r.paretovariate(1.1) * 40) % (nskus + nskus // 8))
        else:
            k = sku(r.randrange(nskus + nskus // 8))
        w.writerow(['2026-11-%02d %02d:%02d' % (1 + i % 30, r.randrange(24), r.randrange(60)),
                    'u%06d' % r.randrange(300000), k, r.randrange(1, 6), r.choice(places)])
