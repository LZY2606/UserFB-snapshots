#!/usr/bin/env python3
"""Run --window-pi with an accessibility mask on a simulated cohort and print a summary."""
import os, resource, subprocess, sys

VCFTOOLS, WORK = sys.argv[1], sys.argv[2]
HERE = os.path.dirname(os.path.abspath(__file__))
WIN, STEP = 10000, 2000


def sh(args):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def simulate(name, *extra):
    d = os.path.join(WORK, name)
    if not os.path.exists(os.path.join(d, "cohort.vcf")):
        sh([sys.executable, os.path.join(HERE, "simulate.py"), "--out", d, *extra])
    return d


def reexport_mask(src, dst, width):
    seqs, cur = [], None
    for line in open(src):
        line = line.rstrip("\n")
        if line.startswith(">"):
            cur = [line[1:], []]
            seqs.append(cur)
        elif cur is not None:
            cur[1].append(line)
    with open(dst, "w") as f:
        for name, parts in sorted(seqs):
            s = "".join(parts)
            f.write(">" + name + "\n")
            for i in range(0, len(s), width):
                f.write(s[i:i + width] + "\n")


def rewrite_missing(src, dst):
    with open(src) as fi, open(dst, "w") as fo:
        for line in fi:
            if line.startswith("#"):
                fo.write(line)
                continue
            t = line.rstrip("\n").split("\t")
            t[9:] = ["./." if g == "." else g for g in t[9:]]
            fo.write("\t".join(t) + "\n")


def window_pi(vcf, mask, tag):
    out = os.path.join(WORK, tag)
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    args = [VCFTOOLS, "--vcf", vcf, "--window-pi", str(WIN), "--window-pi-step", str(STEP), "--out", out]
    if mask:
        args[3:3] = ["--mask", mask]
    sh(args)
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    cpu = (after.ru_utime - before.ru_utime) + (after.ru_stime - before.ru_stime)
    rows = [l.split("\t") for l in open(out + ".windowed.pi").read().splitlines()[1:]]
    pis = [float(r[5]) for r in rows]
    mean = sum(pis) / len(pis) if pis else float("nan")
    print(f"{tag:<28} windows={len(rows):<6} mean_pi={mean:.6g}  cpu={cpu:.2f}s")
    return rows


print("# cohort A: 2 chromosomes + 200 scaffolds, 60 samples")
a = simulate("cohortA")
reexport_mask(os.path.join(a, "mask.fa"), os.path.join(a, "mask_reexported.fa"), 80)
rewrite_missing(os.path.join(a, "cohort.vcf"), os.path.join(a, "cohort_missing_rewritten.vcf"))
window_pi(os.path.join(a, "cohort.vcf"), os.path.join(a, "mask.fa"), "A.mask")
window_pi(os.path.join(a, "cohort.vcf"), os.path.join(a, "mask_reexported.fa"), "A.mask_reexported")
window_pi(os.path.join(a, "cohort_missing_rewritten.vcf"), os.path.join(a, "mask.fa"), "A.missing_rewritten.mask")

print("# cohort B: 1 chromosome + 800 small scaffolds, 40 samples")
b = simulate("cohortB", "--seed", "2", "--samples", "40", "--big", "1", "--scaffolds", "800", "--scaf-min", "2000", "--scaf-max", "8000")
window_pi(os.path.join(b, "cohort.vcf"), None, "B.nomask")
window_pi(os.path.join(b, "cohort.vcf"), os.path.join(b, "mask.fa"), "B.mask")
