#!/usr/bin/env python3
"""Simulate a draft-assembly cohort: VCF + accessibility mask (FASTA-like digits)."""
import argparse, random, os
ap = argparse.ArgumentParser()
ap.add_argument("--out", required=True)
ap.add_argument("--seed", type=int, default=1)
ap.add_argument("--samples", type=int, default=60)
ap.add_argument("--big", type=int, default=2)
ap.add_argument("--big-len", type=int, default=300000)
ap.add_argument("--scaffolds", type=int, default=200)
ap.add_argument("--scaf-min", type=int, default=4000)
ap.add_argument("--scaf-max", type=int, default=16000)
ap.add_argument("--snp-every", type=int, default=150)
ap.add_argument("--miss", type=float, default=0.02)
ap.add_argument("--dot-frac", type=float, default=0.5, help="fraction of records writing missing as '.'")
ap.add_argument("--width", type=int, default=60)
a = ap.parse_args()
R = random.Random(a.seed)
os.makedirs(a.out, exist_ok=True)
contigs = [(f"chr{i+1}", a.big_len) for i in range(a.big)]
contigs += [(f"scaffold_{i+1}", R.randint(a.scaf_min, a.scaf_max)) for i in range(a.scaffolds)]
# mask: runs of accessible (0) / inaccessible (1..9)
mask = {}
for name, L in contigs:
    buf = []
    while len(buf) < L:
        if R.random() < 0.7:
            buf.extend("0" * R.randint(50, 2000))
        else:
            buf.extend(str(R.randint(1, 9)) * R.randint(20, 800))
    mask[name] = "".join(buf[:L])
with open(os.path.join(a.out, "mask.fa"), "w") as f:
    for name, L in contigs:
        f.write(f">{name}\n")
        s = mask[name]
        for i in range(0, L, a.width):
            f.write(s[i:i + a.width] + "\n")
N = a.samples
with open(os.path.join(a.out, "cohort.vcf"), "w") as f:
    f.write("##fileformat=VCFv4.2\n")
    for name, L in contigs:
        f.write(f"##contig=<ID={name},length={L}>\n")
    f.write('##FORMAT=<ID=GT,Number=1,Type=String,Description="Genotype">\n')
    f.write("#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\t" + "\t".join(f"S{i+1:03d}" for i in range(N)) + "\n")
    for name, L in contigs:
        pos = 0
        while True:
            pos += R.randint(1, 2 * a.snp_every)
            if pos > L:
                break
            p = min(0.5, R.betavariate(0.3, 1.5))  # many rare variants
            nalt = 2 if R.random() < 0.03 else 1
            dotrec = R.random() < a.dot_frac
            gts = []
            for _ in range(N):
                if R.random() < a.miss:
                    gts.append("." if dotrec else "./.")
                    continue
                al = []
                for _h in range(2):
                    if R.random() < p:
                        al.append(str(R.randint(1, nalt)))
                    else:
                        al.append("0")
                gts.append("/".join(al))
            alt = "T" if nalt == 1 else "T,G"
            f.write(f"{name}\t{pos}\t.\tA\t{alt}\t50\tPASS\t.\tGT\t" + "\t".join(gts) + "\n")
