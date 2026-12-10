#!/usr/bin/env python3
# Synthetic stand-in for the nightly CNV annotation job:
#   calls.tsv    per-sample CNV calls (target)
#   catalog.tsv  population catalog of known events (source); recent
#                releases also contain arm-level / whole-chromosome events
import random, sys, os
out = sys.argv[1] if len(sys.argv) > 1 else '.'
nevents = int(sys.argv[2]) if len(sys.argv) > 2 else 60000
r = random.Random(2026)
L = 60_000_000
genes = ['G%05d' % i for i in range(5000)]
rows = []
for c in (1, 2):
    ch = 'chr%d' % c
    rows.append((ch, r.randint(1, 900000), L - r.randint(1, 900000), 'ARM', 'ARM%dq' % c))
    for i in range(nevents):
        b = r.randint(1, L); e = b + r.randint(30, 15000)
        rows.append((ch, b, e, r.choice(('DEL', 'DUP', 'CN0')), r.choice(genes)))
r.shuffle(rows)
with open(os.path.join(out, 'catalog.tsv'), 'w') as f:
    f.write('#chr\tbeg\tend\ttype\tgene\tid\n')
    for k, (ch, b, e, t, g) in enumerate(rows):
        f.write(f'{ch}\t{b}\t{e}\t{t}\t{g}\tE{k}\n')
with open(os.path.join(out, 'calls.tsv'), 'w') as f:
    f.write('#CHROM\tSTART\tEND\tSAMPLE\tGENE\n')
    for c in (1, 2):
        for i in range(20000):
            b = r.randint(1, L); e = b + r.randint(50, 5000)
            f.write(f'chr{c}\t{b}\t{e}\ts{r.randint(1, 40)}\t.\n')
