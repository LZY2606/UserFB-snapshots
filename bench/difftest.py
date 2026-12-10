#!/usr/bin/env python3
"""Differential test: old seqtk subseq vs new, byte-for-byte.
usage: difftest.py <orig> <new> [iterations]
"""
import os, random, subprocess, sys, tempfile, gzip

ORIG, NEW = sys.argv[1], sys.argv[2]
N = int(sys.argv[3]) if len(sys.argv) > 3 else 200

ALPH = b"ACGTacgtNn-RYSWKMBDHV"

def rand_seq(rng, n):
    return bytes(ALPH[rng.randrange(len(ALPH))] for _ in range(n))

def make_records(rng, allow_empty=True, allow_dup=True, fastq=True):
    """Return (name, comment, seq, qual or None) records, possibly weird."""
    nrec = rng.randrange(0, 8)
    recs = []
    prev = None
    for i in range(nrec):
        if allow_dup and prev is not None and rng.random() < 0.25:
            name = prev
        else:
            name = b"r%d" % rng.randrange(0, 5)
        prev = name
        ln = rng.randrange(0, 40) if allow_empty else rng.randrange(1, 40)
        seq = rand_seq(rng, ln)
        comment = b""
        r = rng.random()
        if r < 0.2: comment = b"c " + rand_seq(rng, rng.randrange(1, 8))
        elif r < 0.3: comment = b"\r"   # lone CR comment
        elif r < 0.35: comment = b""    # no comment
        is_fq = fastq and rng.random() < 0.5
        qual = rand_seq(rng, ln) if is_fq else None
        recs.append((name, comment, seq, qual))
    return recs

def render(rng, recs, mode):
    out = bytearray()
    nl = b"\r\n" if mode == "crlf" else b"\n"
    for name, comment, seq, qual in recs:
        out += b"@" if qual is not None else b">"
        out += name
        if comment:
            out += b" " + comment
        out += nl
        # wrap seq, maybe blank lines
        w = rng.randrange(0, 20) if rng.random() < 0.5 else len(seq) + 1
        if w <= 0: w = 1
        for i in range(0, len(seq), w):
            out += seq[i:i+w] + nl
            if rng.random() < 0.1: out += nl
        if qual is not None:
            out += b"+" + nl
            qw = rng.randrange(0, 20) if rng.random() < 0.5 else len(qual) + 1
            if qw <= 0: qw = 1
            for i in range(0, len(qual), qw):
                out += qual[i:i+qw] + nl
                if rng.random() < 0.1: out += nl
    return bytes(out)

def make_bed(rng, recs):
    lines = []
    if recs:
        names = list({r[0] for r in recs})
        for _ in range(rng.randrange(0, 10)):
            name = rng.choice(names) if rng.random() < 0.8 else b"missing%d" % rng.randrange(3)
            kind = rng.random()
            if kind < 0.15:
                # column one alone: in default mode this is a whole record,
                # but -s/-t mode with it hits a known bug in the old code
                lines.append(name)
            elif kind < 0.25:
                a = rng.randrange(0, 60)
                lines.append(b"%s\t%d" % (name, a))
            else:
                a = rng.randrange(0, 60)
                b = a + rng.randrange(0, 60)
                strand = b"\t+" if rng.random() < 0.5 else b"\t-"
                if rng.random() < 0.3:
                    lines.append(b"%s\t%d\t%d\tx\t0%s" % (name, a, b, strand))
                else:
                    lines.append(b"%s\t%d\t%d" % (name, a, b))
        if rng.random() < 0.2: lines.append(b"")
    data = b"\n".join(lines)
    if rng.random() < 0.2: data = data.replace(b"\n", b"\r\n")
    if data: data += b"\n"
    return data

def run(binary, args, infile, use_stdin, bedfile, gz):
    cmd = [binary, "subseq"] + args + (["-"] if use_stdin else [infile]) + [bedfile]
    with open(infile, "rb") as f:
        p = subprocess.run(cmd, stdin=f if use_stdin else subprocess.DEVNULL,
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return p.stdout, p.stderr, p.returncode

fails = 0
os.makedirs("bench/fails", exist_ok=True)
with tempfile.TemporaryDirectory(dir=os.path.abspath(".")) as d:
    for it in range(N):
        rng = random.Random(it)
        recs = make_records(rng)
        mode = rng.choice(["unix", "crlf", "mix"])
        raw = render(rng, recs, "unix" if mode == "mix" else mode)
        if mode == "mix":
            raw = raw.replace(b"\r\n", b"\n")
            parts = raw.split(b"\n")
            raw = b"".join(p + (b"\r\n" if rng.random() < 0.5 else b"\n") for p in parts[:-1]) + parts[-1]
        # truncate anywhere sometimes
        if rng.random() < 0.15 and raw:
            cut = rng.randrange(0, len(raw))
            raw = raw[:cut]
        gz = rng.random() < 0.2
        infile = os.path.join(d, "in.dat")
        if gz:
            with gzip.open(infile, "wb") as f:
                f.write(raw)
        else:
            open(infile, "wb").write(raw)
        bedfile = os.path.join(d, "reg.txt")
        open(bedfile, "wb").write(make_bed(rng, recs))
        args = []
        if rng.random() < 0.35: args += ["-t"]
        if rng.random() < 0.3: args += ["-s"]
        if rng.random() < 0.4:
            lv = rng.choice([0, 1, 3, 10, 60, 1000]) if rng.random() < 0.3 else rng.randrange(0, 100)
            args += ["-l", str(lv)]
        use_stdin = rng.random() < 0.2
        results = []
        for binary in (ORIG, NEW):
            o, e, rc = run(binary, args, infile, use_stdin, bedfile, False)
            results.append((o, e, rc))
        if results[0] != results[1]:
            fails += 1
            tag = "fail_%d" % it
            print("FAIL iter", it, "args", args, "stdin", use_stdin, "mode", mode)
            open(os.path.join("bench/fails", tag + "_in.dat"), "wb").write(raw)
            open(os.path.join("bench/fails", tag + "_reg.txt"), "wb").write(open(bedfile, "rb").read())
            open(os.path.join("bench/fails", tag + "_args.txt"), "w").write(" ".join(args) + ("\nstdin" if use_stdin else "\nfile"))
            print("  orig out", len(results[0][0]), "new out", len(results[1][0]))
            print("  stderr same:", results[0][1] == results[1][1], "rc", results[0][2], results[1][2])
            if fails > 5: break
print("done, failures:", fails)
sys.exit(1 if fails else 0)
