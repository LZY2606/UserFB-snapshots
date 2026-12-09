#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
#
# Differential fuzzing for xzseek: mutate valid .xz files, then verify
#   * the ASan/UBSan xzseek-cli sequential sweep never reports a sanitizer
#     error, crashes or hangs;
#   * whenever system `xz -t` rejects a mutation, xzseek's sequential sweep
#     does not return success (it must report an error, ideally CORRUPT);
#   * whenever `xz -t` accepts a mutation, the size/CRC printed by
#     xzseek-cli -t match `xz -dc`;
#   * the in-process crand harness (random reads on a corrupt file) only
#     returns XZS_OK or XZS_ERR_CORRUPT and stays sanitizer-clean.
#
# Writes only under extra/xzseek/build/fuzz.

import os
import random
import subprocess
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
BUILD = os.path.join(HERE, "build")
FUZZ = os.path.join(BUILD, "fuzz")
ASAN_LZMA = os.path.join(BUILD, "asan", "lzma", "liblzma.a")
CLI = os.path.join(FUZZ, "xzseek-cli-asan")
TEST = os.path.join(FUZZ, "xzs_test-asan")

SEEDS = [
    os.path.join(HERE, "samples", "good-multi.xz"),
    os.path.join(ROOT, "tests/files/good-1-lzma2-4.xz"),
    os.path.join(ROOT, "tests/files/good-1-check-sha256.xz"),
    os.path.join(ROOT, "tests/files/good-1-delta-lzma2.tiff.xz"),
    os.path.join(BUILD, "corpus/gen/concat-3-pad4.xz"),
    os.path.join(BUILD, "corpus/gen/mb-pattern-b333.xz"),
    os.path.join(ROOT, "tests/files/good-0catpad-empty.xz"),
]

ASAN_ENV = dict(os.environ,
                ASAN_OPTIONS="detect_leaks=0:abort_on_error=0",
                UBSAN_OPTIONS="halt_on_error=0:print_stacktrace=1")


def sh(cmd, timeout=120, env=None):
    return subprocess.run(cmd, capture_output=True, timeout=timeout, env=env)


def build():
    os.makedirs(FUZZ, exist_ok=True)
    inc = "-I" + os.path.join(ROOT, "src/liblzma/api")
    libs = [os.path.join(HERE, "xzseek-cli.c"),
            os.path.join(HERE, "xzseek.c"),
            os.path.join(HERE, "xzs_block.c"), ASAN_LZMA]
    r = sh(["cc", "-O1", "-g", "-fno-omit-frame-pointer",
            "-fsanitize=address,undefined", inc, "-o", CLI] + libs)
    if r.returncode != 0:
        print(r.stderr.decode()); sys.exit(2)
    r = sh(["cc", "-O1", "-g", "-fno-omit-frame-pointer",
            "-fsanitize=address,undefined", inc, "-o", TEST,
            os.path.join(HERE, "xzs_test.c"),
            os.path.join(HERE, "xzseek.c"),
            os.path.join(HERE, "xzs_block.c"), ASAN_LZMA])
    if r.returncode != 0:
        print(r.stderr.decode()); sys.exit(2)


def mutate(data, rnd):
    m = bytearray(data)
    kind = rnd.randrange(6)
    if kind == 0:  # random byte flips
        for _ in range(rnd.randint(1, 12)):
            m[rnd.randrange(len(m))] ^= 1 << rnd.randrange(8)
    elif kind == 1:  # truncate
        m = m[:rnd.randint(1, len(m))]
    elif kind == 2:  # insert bytes
        for _ in range(rnd.randint(1, 8)):
            m.insert(rnd.randrange(len(m) + 1), rnd.randrange(256))
    elif kind == 3:  # append
        m += bytes(rnd.randrange(256) for _ in range(rnd.randint(1, 64)))
    elif kind == 4:  # overwrite a range
        pos = rnd.randrange(len(m))
        for i in range(rnd.randint(1, 32)):
            if pos + i < len(m):
                m[pos + i] = rnd.randrange(256)
    else:  # duplicate a chunk (stream-like splice)
        if len(m) > 64:
            p = rnd.randrange(len(m) // 2)
            ln = rnd.randint(1, min(4096, len(m) - p))
            m[p:p] = m[p:p + ln]
    return bytes(m)


def sanitizer_text(out):
    txt = out.decode("utf-8", "replace")
    hits = []
    for marker in ("ERROR: AddressSanitizer", "runtime error:",
                   "SUMMARY: AddressSanitizer", "AddressSanitizer:"):
        if marker in txt:
            hits.append(marker)
    return hits, txt


def main():
    build()
    rnd = random.Random(20261209)
    n_mut = int(sys.argv[1]) if len(sys.argv) > 1 else 160
    crit = []
    misses = []
    code_dist = {}
    xz_ok = 0
    xz_bad = 0
    for i in range(n_mut):
        seed = SEEDS[i % len(SEEDS)]
        data = open(seed, "rb").read()
        mut = mutate(data, rnd)
        p = os.path.join(FUZZ, f"mut{i:04d}.xz")
        open(p, "wb").write(mut)

        # Oracle: system xz -t.
        try:
            xt = sh(["xz", "-t", p], timeout=60)
        except subprocess.TimeoutExpired:
            continue
        xz_rejects = xt.returncode != 0
        if xz_rejects:
            xz_bad += 1
        else:
            xz_ok += 1

        # ASan sequential sweep (small window to exercise chunking).
        try:
            r = sh([CLI, "-t", p, "4096"], timeout=60, env=ASAN_ENV)
        except subprocess.TimeoutExpired:
            crit.append(f"{os.path.basename(p)} TIMEOUT seq")
            continue
        hits, txt = sanitizer_text(r.stdout + r.stderr)
        if hits or r.returncode < 0 or r.returncode in (134, 139):
            crit.append(f"{os.path.basename(p)} seq rc={r.returncode} "
                        f"hits={hits}\n{txt[-1200:]}")
            continue
        if r.returncode != 0:
            # CLI exit = 10 + XZS code.
            code = r.returncode - 10
            code_dist[code] = code_dist.get(code, 0) + 1
        else:
            code_dist[0] = code_dist.get(0, 0) + 1

        # Differential: xz rejects but xzseek succeeded.
        if xz_rejects and r.returncode == 0:
            misses.append(f"{os.path.basename(p)} seed={os.path.basename(seed)} "
                          f"xzrc={xt.returncode} xzerr={xt.stderr.decode('utf-8','replace')[:120]} "
                          f"xzs={r.stdout.decode().strip()}")

        # If xz accepts, the CRC/size must match xz -dc.
        if not xz_rejects and r.returncode == 0:
            try:
                dc = sh(["xz", "-dc", p], timeout=60)
                ref = dc.stdout
                line = r.stdout.decode().strip().split()
                if len(line) == 2:
                    size, crc = int(line[0]), int(line[1], 16)
                    if size != len(ref) or crc != (zlib.crc32(ref) & 0xffffffff):
                        misses.append(f"{os.path.basename(p)} GOOD MISMATCH "
                                      f"xzs={line} ref=({len(ref)},"
                                      f"{zlib.crc32(ref) & 0xffffffff:08x})")
            except subprocess.TimeoutExpired:
                pass

        # ASan random-read contract on every mutation (in-process).
        try:
            rr = sh([TEST, "crand", p, "30"], timeout=90, env=ASAN_ENV)
        except subprocess.TimeoutExpired:
            crit.append(f"{os.path.basename(p)} TIMEOUT crand")
            continue
        hits, rtxt = sanitizer_text(rr.stdout + rr.stderr)
        if hits or rr.returncode < 0 or rr.returncode in (134, 139):
            crit.append(f"{os.path.basename(p)} crand rc={rr.returncode} "
                        f"hits={hits}\n{rtxt[-1200:]}")
            continue
        if rr.returncode != 0 and not rtxt.startswith("CRAND_OK"):
            # crand returns 20+err only for non-CORRUPT open failures;
            # FORMAT(2)/CORRUPT(3) open rejection is acceptable.
            if not ("CRAND_OPEN err=2" in rtxt or
                    "CRAND_OPEN err=3" in rtxt or
                    rtxt.startswith("CRAND_OK")):
                crit.append(f"{os.path.basename(p)} crand unexpected rc="
                            f"{rr.returncode} {rtxt.strip()[:200]}")

    print(f"mutations={n_mut} xz_ok={xz_ok} xz_bad={xz_bad}")
    print("xzs seq code distribution (0=success,3=corrupt,2=format,4=unsupported):",
          dict(sorted(code_dist.items())))
    if misses:
        print(f"\nDIFFERENTIAL MISSES ({len(misses)}):")
        for m in misses[:40]:
            print("  MISS " + m)
    if crit:
        print(f"\nCRITICAL ({len(crit)}):")
        for c in crit[:20]:
            print("  CRIT " + c)
        sys.exit(1)
    if misses:
        sys.exit(2)
    print("FUZZ OK: no sanitizer/crash/hang, no differential miss")


if __name__ == "__main__":
    main()
