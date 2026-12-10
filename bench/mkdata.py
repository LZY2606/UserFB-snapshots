#!/usr/bin/env python3
"""Generate a synthetic draft assembly, a nanopore-like FASTQ and region lists.
usage: mkdata.py <outdir>"""
import os, random, sys

NT = bytes.maketrans(bytes(range(256)), b"ACGT" * 63 + b"ACGN")
QV = bytes.maketrans(bytes(range(256)), bytes(35 + i % 37 for i in range(256)))


def fasta(f, name, s, w=60):
    f.write(b">" + name + b"\n")
    for i in range(0, len(s), w):
        f.write(s[i:i + w] + b"\n")


def main(out):
    rng = random.Random(42)
    os.makedirs(out, exist_ok=True)
    seqs = [(b"chr7", 2_000_000), (b"chr7_KI270803v1_alt", 1_000_000),
            (b"chrUn_GL000220v1", 30_000_000), (b"chr21", 1_500_000)]
    seqs += [(b"tig%05d" % i, rng.randrange(500, 8000)) for i in range(4000)]
    bed = []
    with open(os.path.join(out, "asm.fa"), "wb") as f:
        for name, n in seqs:
            fasta(f, name, rng.randbytes(n).translate(NT))
            if name in (b"chr7", b"chr21"):
                for _ in range(6000):
                    a = rng.randrange(0, n - 1000)
                    bed.append(b"%s\t%d\t%d\n" % (name, a, a + rng.randrange(50, 800)))
            elif name.startswith(b"tig") and rng.random() < 0.03:
                bed.append(name + b"\n")
    rng.shuffle(bed)
    open(os.path.join(out, "asm.bed"), "wb").writelines(bed)
    names = []
    with open(os.path.join(out, "ont.fq"), "wb") as f:
        for i in range(300):
            n = 8_000_000 if i == 120 else rng.randrange(1000, 30000)
            name = b"read-%06x" % rng.getrandbits(24)
            f.write(b"@" + name + b" ch=%d\n" % (i % 256) + rng.randbytes(n).translate(NT)
                    + b"\n+\n" + rng.randbytes(n).translate(QV) + b"\n")
            if i % 10 == 3:
                names.append(name + b"\n")
    open(os.path.join(out, "ont.lst"), "wb").writelines(names)


if __name__ == "__main__":
    main(sys.argv[1])
