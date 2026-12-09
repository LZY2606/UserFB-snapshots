#!/usr/bin/env python3
"""Recreate the shape of our monorepo checkout after a full build: a long root
.gitignore, one .gitignore per package, sources next to build artefacts.
usage: gen_monorepo.py <outdir> <seed> <packages> [entries_per_pkg] [body_scale]"""
import os, random, sys

out, seed, npkg = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
fpp = int(sys.argv[4]) if len(sys.argv) > 4 else 60
scale = int(sys.argv[5]) if len(sys.argv) > 5 else 1
rnd = random.Random(seed)

EXTS_SRC = ["c", "h", "py", "go", "ts", "js", "rs", "java", "md", "yaml", "json", "txt"]
EXTS_JUNK = ["o", "a", "so", "pyc", "pyo", "class", "log", "tmp", "swp", "bak", "obj", "dSYM", "orig", "rej",
             "out", "lock", "cache", "map", "d", "gcda", "gcno", "egg", "whl", "jar", "war", "ear", "iml", "ipr",
             "iws", "pid", "seed", "lcov", "tgz", "zip", "dll", "exe", "pdb", "ilk", "exp", "lib", "dylib"]
WORDS = ["alpha", "beta", "gamma", "delta", "core", "util", "net", "io", "proto", "store", "auth", "cache", "queue",
         "sched", "trace", "metric", "config", "parser", "render", "codec", "index", "shard", "raft", "wal", "query"]
DIRS_IGN = ["build", "dist", "out", "target", "node_modules", "coverage", ".tox", "__pycache__", "vendor", "tmp",
            "bazel-out", "cmake-build-debug", "logs", "gen", ".cache", "site", "htmlcov", "obj", "bin", "pkg"]


def root_gitignore():
    lines = ["# generated monorepo ignores"]
    for e in EXTS_JUNK:
        lines.append("*." + e)
    for d in DIRS_IGN:
        lines.append(d + "/")
    # long tail of tool / editor / generated artefacts accumulated over the years
    for i in range(900):
        k = rnd.random()
        w = rnd.choice(WORDS) + str(rnd.randrange(1000))
        if k < 0.35:
            lines.append("*." + w)
        elif k < 0.55:
            lines.append(w)
        elif k < 0.70:
            lines.append(w + "/")
        elif k < 0.82:
            lines.append("/%s/%s" % (rnd.choice(WORDS), w))
        elif k < 0.90:
            lines.append("%s/%s.out" % (rnd.choice(WORDS), w))
        elif k < 0.96:
            lines.append(w + "_*.gen." + rnd.choice(EXTS_SRC))
        else:
            lines.append("*.%s.%s" % (w, rnd.choice(EXTS_SRC)))
    lines.append("!keep.log")
    rnd.shuffle(lines)
    return "\n".join(lines) + "\n"


def pkg_gitignore():
    lines = []
    for e in rnd.sample(EXTS_JUNK, 12):
        lines.append("*." + e)
    for d in rnd.sample(DIRS_IGN, 6):
        lines.append(d + "/")
    for i in range(rnd.randrange(30, 90)):
        w = rnd.choice(WORDS) + str(rnd.randrange(1000))
        lines.append(rnd.choice(["*." + w, w, w + "/", "/" + w, "*.min." + rnd.choice(["js", "css"])]))
    return "\n".join(lines) + "\n"


def body(nlines):
    out = []
    for _ in range(nlines):
        k = rnd.random()
        if k < 0.35:
            out.append("    err := %s.%s(ctx, %s%d)\n" % (rnd.choice(WORDS), rnd.choice(WORDS).title(), rnd.choice(WORDS), rnd.randrange(100)))
        elif k < 0.7:
            out.append("    %s_%s = %d  # %s %s\n" % (rnd.choice(WORDS), rnd.choice(WORDS), rnd.randrange(10**6), rnd.choice(WORDS), rnd.choice(WORDS)))
        else:
            out.append("\n")
    return "".join(out)


os.makedirs(out, exist_ok=True)
with open(os.path.join(out, ".gitignore"), "w") as f:
    f.write(root_gitignore())
for p in range(npkg):
    pdir = os.path.join(out, "services" if p % 3 else "libs", "%s-%d" % (rnd.choice(WORDS), p))
    os.makedirs(pdir, exist_ok=True)
    with open(os.path.join(pdir, ".gitignore"), "w") as f:
        f.write(pkg_gitignore())
    subdirs = [os.path.join(pdir, "src", *[rnd.choice(WORDS) for _ in range(rnd.randrange(1, 4))])
               for _ in range(rnd.randrange(4, 12))]
    for d in subdirs:
        os.makedirs(d, exist_ok=True)
    for i in range(fpp):
        d = rnd.choice(subdirs)
        r = rnd.random()
        if r < 0.3:
            name = "%s_%d.%s" % (rnd.choice(WORDS), i, rnd.choice(EXTS_SRC))
        elif r < 0.9:
            name = "%s_%d.%s" % (rnd.choice(WORDS), i, rnd.choice(EXTS_JUNK))
        else:
            name = "%s.%s_%d.test.%s" % (rnd.choice(WORDS), rnd.choice(WORDS), i, rnd.choice(EXTS_SRC))
        with open(os.path.join(d, name), "w") as f:
            f.write(body(rnd.randrange(20, 120) * scale) if r < 0.3 or r >= 0.9 else "\x7fELF junk %d\n" % i)
            if rnd.random() < 0.05:
                f.write("TODO(perf): needle %d\n" % i)
    for d in rnd.sample(DIRS_IGN, 2):
        dd = os.path.join(pdir, d)
        os.makedirs(dd, exist_ok=True)
        with open(os.path.join(dd, "junk.txt"), "w") as f:
            f.write("needle in ignored dir\n")
