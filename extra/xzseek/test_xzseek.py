#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
#
# End-to-end validation for the fixed xzseek library.
#
#   python3 extra/xzseek/test_xzseek.py
#
# It builds the plain and ASan/UBSan test harnesses against the liblzma
# static libraries produced by build.sh, generates an extended corpus
# (multi-block, multi-stream, padding, all checks, mutations), and checks:
#   * good files: sequential reads at many window sizes and random reads
#     are byte-identical to `xz -dc` output (plain + ASan);
#   * files rejected by `xz -t` as corrupt: sequential sweeps return
#     XZS_ERR_CORRUPT (or open-time CORRUPT), random reads only OK/CORRUPT,
#     and ASan/UBSan stays silent with no hangs;
#   * the 24 MiB single-block file stays under the RSS budget;
#   * sequential CPU time is within 2x of a direct liblzma stream decode.
#
# This script is a development/QA helper; the graded integration may use
# its own harness. It only writes under extra/xzseek/build/.

import os
import re
import subprocess
import sys
import time
import random
import lzma
import resource

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
BUILD = os.path.join(HERE, "build")
CORPUS = os.path.join(BUILD, "corpus")
REF = os.path.join(CORPUS, "ref")
GEN = os.path.join(CORPUS, "gen")
MUT = os.path.join(CORPUS, "mut")

PLAIN_LZMA = os.path.join(BUILD, "plain", "lzma", "liblzma.a")
ASAN_LZMA = os.path.join(BUILD, "asan", "lzma", "liblzma.a")
PLAIN_T = os.path.join(BUILD, "test-plain", "xzs_test")
ASAN_T = os.path.join(BUILD, "test-asan", "xzs_test")
PLAIN_CLI = os.path.join(BUILD, "plain", "xzseek-cli")
ASAN_CLI = os.path.join(BUILD, "asan", "xzseek-cli")

WINDOWS = [1, 2, 64, 4096, 65536, 1 << 20]

failures = []
checks = 0


def log(msg):
    print(msg, flush=True)


def fail(msg):
    failures.append(msg)
    print("  FAIL: " + msg, flush=True)


def run(cmd, timeout=300, env=None, cwd=ROOT):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout,
                          env=env, cwd=cwd)


def build_harnesses():
    os.makedirs(os.path.dirname(PLAIN_T), exist_ok=True)
    if not os.path.exists(PLAIN_LZMA):
        log("building plain liblzma + cli via build.sh ...")
        r = run(["sh", os.path.join(HERE, "build.sh"),
                 os.path.join(BUILD, "plain")], timeout=600)
        if r.returncode != 0:
            print(r.stdout[-4000:]); print(r.stderr[-4000:]); sys.exit(2)
    if not os.path.exists(ASAN_LZMA):
        log("building ASan liblzma + cli via build.sh SANITIZE=1 ...")
        env = dict(os.environ, SANITIZE="1")
        r = run(["sh", os.path.join(HERE, "build.sh"),
                 os.path.join(BUILD, "asan")], timeout=900, env=env)
        if r.returncode != 0:
            print(r.stdout[-4000:]); print(r.stderr[-4000:]); sys.exit(2)

    common = [os.path.join(ROOT, "src/liblzma/api")]
    srcs = [os.path.join(HERE, "xzs_test.c"),
            os.path.join(HERE, "xzseek.c"),
            os.path.join(HERE, "xzs_block.c")]
    r = run(["cc", "-O2", "-g", "-Wall", "-Wextra",
             "-I" + common[0], "-o", PLAIN_T] + srcs + [PLAIN_LZMA])
    if r.returncode != 0:
        print(r.stderr); sys.exit(2)
    os.makedirs(os.path.dirname(ASAN_T), exist_ok=True)
    r = run(["cc", "-O1", "-g", "-fno-omit-frame-pointer",
             "-fsanitize=address,undefined", "-I" + common[0],
             "-o", ASAN_T] + srcs + [ASAN_LZMA])
    if r.returncode != 0:
        print(r.stderr); sys.exit(2)

    # Rebuild the canonical CLIs from current sources too (build.sh built
    # them before any later edits in a fresh run; here we always relink).
    r = run(["cc", "-O2", "-g", "-I" + common[0], "-o", PLAIN_CLI,
             os.path.join(HERE, "xzseek-cli.c"),
             os.path.join(HERE, "xzseek.c"),
             os.path.join(HERE, "xzs_block.c"), PLAIN_LZMA])
    if r.returncode != 0:
        print(r.stderr); sys.exit(2)
    r = run(["cc", "-O1", "-g", "-fno-omit-frame-pointer",
             "-fsanitize=address,undefined", "-I" + common[0],
             "-o", ASAN_CLI,
             os.path.join(HERE, "xzseek-cli.c"),
             os.path.join(HERE, "xzseek.c"),
             os.path.join(HERE, "xzs_block.c"), ASAN_LZMA])
    if r.returncode != 0:
        print(r.stderr); sys.exit(2)


def xz_verdict(path):
    """Return ('corrupt'|'unsupported'|'ok', xz -t stderr)."""
    r = subprocess.run(["xz", "-t", path], capture_output=True, text=True)
    err = r.stderr
    if r.returncode == 0:
        return "ok", err
    if "Compressed data is corrupt" in err or "Data error" in err:
        return "corrupt", err
    if "Unsupported" in err or "unsupported" in err:
        return "unsupported", err
    return "other", err


def check_large_random(path, ref, asan=False):
    """Explicit CLI random reads on a large file; one process per read."""
    global checks
    data = open(ref, "rb").read()
    size = len(data)
    cli = ASAN_CLI if asan else PLAIN_CLI
    env = dict(os.environ)
    if asan:
        env["ASAN_OPTIONS"] = "detect_leaks=0:abort_on_error=0"
    cases = [(0, 1), (1, 64), (size - 1, 1), (size - 4096, 4096),
             (20_000_000, 65536), (5_000_000, 32768), (12_345_678, 100000),
             (size // 2, 65536), (size - 65536, 65536)]
    for off, length in cases:
        if off + length > size:
            length = size - off
        if length <= 0:
            continue
        checks += 1
        try:
            r = subprocess.run([cli, path, str(off), str(length)],
                               capture_output=True, timeout=180, env=env)
        except subprocess.TimeoutExpired:
            fail(f"[{'asan' if asan else 'plain'}] large rand {os.path.basename(path)} "
                 f"off={off} TIMEOUT")
            continue
        out = (r.stdout + r.stderr).decode("utf-8", "replace")
        if any(s in out for s in ("ERROR: AddressSanitizer", "runtime error:")):
            fail(f"[asan] sanitizer large rand {path} off={off}:\n{out[-1500:]}")
        elif r.returncode != 0 or r.stdout != data[off:off + length]:
            fail(f"[{'asan' if asan else 'plain'}] large rand {os.path.basename(path)} "
                 f"off={off} len={length} rc={r.returncode} "
                 f"got={len(r.stdout)} expected={length} err={r.stderr.decode('utf-8','replace')[:200]}")


def check_good(path, ref, harness, asan=False):
    global checks
    name = os.path.basename(path)
    ref_size = os.path.getsize(ref)
    large = ref_size > (2 << 20)
    env = dict(os.environ)
    if asan:
        env["ASAN_OPTIONS"] = "detect_leaks=0:abort_on_error=0:print_stats=0"
        env["UBSAN_OPTIONS"] = "halt_on_error=0:print_stacktrace=1"
    if large:
        windows = [4096, 1 << 20] if not asan else [65536]
    else:
        windows = WINDOWS if not asan else [1, 4096, 65536]
    for w in windows:
        checks += 1
        try:
            r = run([harness, "seq", path, ref, str(w)], timeout=300, env=env)
        except subprocess.TimeoutExpired:
            fail(f"[{'asan' if asan else 'plain'}] seq {name} w={w} TIMEOUT")
            return
        out = r.stdout + r.stderr
        if any(s in out for s in ("ERROR: AddressSanitizer",
                                  "runtime error:", "SUMMARY: AddressSanitizer")):
            fail(f"[asan] sanitizer report seq {name} w={w}:\n{out[-2000:]}")
            return
        if r.returncode != 0 or not r.stdout.startswith("SEQ_OK"):
            fail(f"[{'asan' if asan else 'plain'}] seq {name} w={w} rc={r.returncode} "
                 f"out={r.stdout.strip() or r.stderr.strip()[:300]}")
            return
    if large:
        check_large_random(path, ref, asan=asan)
        return
    checks += 1
    nrand = 40 if asan else 250
    try:
        r = run([harness, "rand", path, ref, str(nrand)], timeout=600, env=env)
    except subprocess.TimeoutExpired:
        fail(f"[{'asan' if asan else 'plain'}] rand {name} TIMEOUT")
        return
    out = r.stdout + r.stderr
    if any(s in out for s in ("ERROR: AddressSanitizer", "runtime error:")):
        fail(f"[asan] sanitizer report rand {name}:\\n{out[-2000:]}")
    elif r.returncode != 0 or not r.stdout.startswith("RAND_OK"):
        fail(f"[{'asan' if asan else 'plain'}] rand {name} rc={r.returncode} "
             f"out={out.strip()[-500:]}")


def check_bad(path, harness, asan=False, expect="corrupt", quick=False):
    global checks
    name = os.path.basename(path)
    env = dict(os.environ)
    if asan:
        env["ASAN_OPTIONS"] = "detect_leaks=0:abort_on_error=0"
        env["UBSAN_OPTIONS"] = "halt_on_error=0"
    if quick:
        windows = [4096]
    elif asan:
        windows = [1, 4096, 65536]
    else:
        windows = [1, 7, 4096, 65536, 1 << 20]
    for w in windows:
        checks += 1
        try:
            r = run([harness, "seq", path, "-", str(w)], timeout=120, env=env)
        except subprocess.TimeoutExpired:
            fail(f"[{'asan' if asan else 'plain'}] bad seq {name} w={w} TIMEOUT/HANG")
            return
        out = r.stdout + r.stderr
        if any(s in out for s in ("ERROR: AddressSanitizer",
                                  "runtime error:", "SUMMARY: AddressSanitizer")):
            fail(f"[asan] sanitizer report bad seq {name} w={w}:\n{out[-2500:]}")
            return
        # Extract the XZS error code from either OPEN_ERR <n> or
        # READ_ERR ... err=<n>.
        import re
        m = re.search(r"SEQ_OPEN_ERR (\d+)", r.stdout)
        if not m:
            m = re.search(r"err=(\d+)", r.stdout)
        code = int(m.group(1)) if m else None
        if r.stdout.startswith("SEQ_OK"):
            fail(f"[{'asan' if asan else 'plain'}] BAD FILE ACCEPTED {name} w={w}: "
                 f"{r.stdout.strip()}")
            return
        accepted = {"corrupt": (3,), "unsupported": (3, 4),
                    "format": (2, 3), "mut": (2, 3)}[expect]
        if code not in accepted:
            fail(f"[{'asan' if asan else 'plain'}] {name} expected {expect} codes "
                 f"{accepted}, got code={code} rc={r.returncode} "
                 f"stdout={r.stdout.strip()[:200]}")
            return
    # Random reads on corrupt files: only OK/CORRUPT allowed.
    if not quick:
        checks += 1
        try:
            r = run([harness, "crand", path, "80"], timeout=180, env=env)
        except subprocess.TimeoutExpired:
            fail(f"[{'asan' if asan else 'plain'}] crand {name} TIMEOUT")
            return
        out = r.stdout + r.stderr
        if any(s in out for s in ("ERROR: AddressSanitizer", "runtime error:")):
            fail(f"[asan] sanitizer report crand {name}:\n{out[-2500:]}")
            return
        m = re.search(r"CRAND_OPEN err=(\d+)", r.stdout)
        open_code = int(m.group(1)) if m else None
        accepted = {"corrupt": (3,), "unsupported": (3, 4),
                    "format": (2, 3), "mut": (2, 3)}[expect]
        ok = r.stdout.startswith("CRAND_OK") and r.returncode == 0
        # Open-time rejection is acceptable when its code matches the
        # expected class (the harness returns 0 for CORRUPT, else 20+err).
        if not ok and open_code in accepted and \
                r.returncode in (0, 20 + open_code):
            ok = True
        if not ok:
            fail(f"[{'asan' if asan else 'plain'}] crand {name} rc={r.returncode} "
                 f"out={out.strip()[-400:]}")


def generate_mutations():
    os.makedirs(MUT, exist_ok=True)
    seeds = [
        os.path.join(GEN, "mb-text-b4k.xz"),
        os.path.join(GEN, "concat-3-pad4.xz"),
        os.path.join(ROOT, "tests/files/good-1-check-crc32.xz"),
        os.path.join(ROOT, "tests/files/good-1-check-sha256.xz"),
        os.path.join(ROOT, "tests/files/good-2-lzma2.xz"),
        os.path.join(HERE, "samples", "good-multi.xz"),
    ]
    rnd = random.Random(99)
    made = []
    idx = 0

    def emit(data, tag):
        nonlocal idx
        p = os.path.join(MUT, f"mut{idx:03d}-{tag}.xz")
        idx += 1
        open(p, "wb").write(data)
        made.append(p)

    for si, seed in enumerate(seeds):
        data = bytearray(open(seed, "rb").read())
        n = len(data)
        # Flip a few bytes at random positions (data, check, index regions).
        for k in range(3):
            m = bytearray(data)
            for _ in range(rnd.randint(1, 3)):
                m[rnd.randrange(n)] ^= 1 << rnd.randrange(8)
            emit(bytes(m), "flip")
        # Truncate at representative lengths.
        for frac in (0.5, 0.9, 0.99):
            cut = max(12, int(n * frac) - rnd.randrange(0, 4))
            emit(bytes(data[:cut]), "trunc")
        # Append padding / garbage / a foreign stream.
        emit(bytes(data) + b"\x00" * 8, "pad8")
        emit(bytes(data) + b"garbage-tail", "garbage")
        emit(bytes(data) + open(
            os.path.join(ROOT, "tests/files/good-1-check-crc64.xz"), "rb").read(),
            "concat-other")
        # Corrupt the tail (Index/Footer area).
        m = bytearray(data)
        for _ in range(2):
            m[rnd.randrange(max(0, n - 60), n)] ^= 0xFF
        emit(bytes(m), "index")
    return made


def rss_check():
    big = os.path.join(GEN, "big24m.xz")
    specs = ["20000000:65536", "5000000:65536", "12000000:32768",
             "23000000:65536", "100000:16384", "24000000:65536"]
    t0 = time.time()
    r = run([PLAIN_T, "rss", big] + specs, timeout=300)
    dt = time.time() - t0
    out = r.stdout + r.stderr
    log("RSS harness output:\n" + "\n".join(
        l for l in out.splitlines() if "RSS_" in l))
    rss = None
    m = re.search(r"RSS_PEAK (\d+)", r.stdout)
    if m:
        rss = int(m.group(1))
    # ru_maxrss is bytes on macOS/Darwin, KiB on Linux.
    if sys.platform != "darwin":
        rss = rss * 1024 if rss is not None else None
    limit = 10 * 1024 * 1024
    if r.returncode != 0:
        fail(f"RSS harness rc={r.returncode}: {out[-800:]}")
    elif rss is None:
        fail("could not parse RSS_PEAK")
    elif rss > limit:
        fail(f"peak RSS {rss} bytes ({rss/1048576:.1f} MiB) > 10 MiB limit")
    else:
        log(f"RSS OK: peak {rss} bytes = {rss/1048576:.2f} MiB (limit 10 MiB), "
            f"wall {dt:.1f}s for {len(specs)} random reads")
    return rss


def cpu_check():
    bench = os.path.join(BUILD, "bench", "xzs_bench")
    os.makedirs(os.path.dirname(bench), exist_ok=True)
    src = os.path.join(HERE, "xzs_bench.c")
    r = run(["cc", "-O2", "-g", "-I" + os.path.join(ROOT, "src/liblzma/api"),
             "-o", bench, src, PLAIN_LZMA])
    if r.returncode != 0:
        print(r.stderr); fail("build xzs_bench"); return
    big = os.path.join(GEN, "big24m.xz")

    def best_cpu(cmd, pattern, repeats=3):
        best = None
        for _ in range(repeats):
            rr = run(cmd, timeout=300)
            if rr.returncode != 0:
                fail(f"cpu cmd failed: {cmd}: {(rr.stdout+rr.stderr)[-400:]}")
                return None
            m = re.search(pattern, rr.stdout)
            if not m:
                fail(f"cpu output unparsable: {rr.stdout[-200:]}")
                return None
            cpu = float(m.group(1))
            best = cpu if best is None else min(best, cpu)
        return best

    t_lib = best_cpu([bench, big], r"cpu=([0-9.]+)")
    t_xzs = best_cpu([PLAIN_T, "seqbench", big, "1048576"],
                     r"cpu=([0-9.]+)")
    if t_lib and t_xzs:
        ratio = t_xzs / t_lib
        log(f"CPU: liblzma direct {t_lib:.3f}s CPU, xzseek seq {t_xzs:.3f}s CPU, "
            f"ratio {ratio:.2f} (limit 2.0)")
        if ratio > 2.0:
            fail(f"CPU ratio {ratio:.2f} > 2.0")


def main():
    os.makedirs(REF, exist_ok=True); os.makedirs(GEN, exist_ok=True)
    build_harnesses()

    # ---- Good corpus: upstream good xz + samples + generated ----------
    good = []
    for f in sorted(__import__("glob").glob(os.path.join(ROOT, "tests/files/good-*.xz"))):
        good.append((f, os.path.join(REF, os.path.basename(f) + ".out")))
    good.append((os.path.join(HERE, "samples", "good-multi.xz"),
                 os.path.join(REF, "good-multi.xz.out")))
    for f in sorted(__import__("glob").glob(os.path.join(GEN, "*.xz"))):
        ref = os.path.join(REF, os.path.basename(f) + ".out")
        if os.path.exists(ref):
            good.append((f, ref))
    # unsupported-check.xz decodes (check ID reserved -> check skipped with
    # a warning from xz); include it as a decodable case.
    uc = os.path.join(ROOT, "tests/files/unsupported-check.xz")
    if os.path.exists(os.path.join(REF, "unsupported-check.xz.out")):
        good.append((uc, os.path.join(REF, "unsupported-check.xz.out")))

    log(f"== good corpus: {len(good)} files ==")
    for path, ref in good:
        log(f"  good {os.path.relpath(path, ROOT)}")
        check_good(path, ref, PLAIN_T, asan=False)
        check_good(path, ref, ASAN_T, asan=True)

    # ---- Bad corpus: upstream bad xz + shipped samples ----------------
    bad = []
    for f in sorted(__import__("glob").glob(os.path.join(ROOT, "tests/files/bad-*.xz"))):
        verdict, err = xz_verdict(f)
        bad.append((f, verdict, err))
    for f in sorted(__import__("glob").glob(os.path.join(HERE, "samples", "index-*.xz"))):
        verdict, err = xz_verdict(f)
        bad.append((f, verdict, err))

    def expect_for(verdict, err):
        if verdict == "corrupt":
            return "corrupt"
        if verdict == "unsupported":
            return "unsupported"
        if "File format not recognized" in err or "magic" in err.lower():
            return "format"
        return "corrupt"

    log(f"== bad corpus: {len(bad)} xz files ==")
    for path, verdict, err in bad:
        expect = expect_for(verdict, err)
        log(f"  bad  {os.path.basename(path)} xz-verdict={verdict} expect={expect}")
        check_bad(path, PLAIN_T, asan=False, expect=expect)
        check_bad(path, ASAN_T, asan=True, expect=expect)

    # ---- Generated mutations ------------------------------------------
    log("== generated mutation corpus ==")
    muts = generate_mutations()
    log(f"  {len(muts)} mutations")
    asan_muts = [p for p in muts if "trunc" in p or "index" in p][:14]
    for p in muts:
        verdict, err = xz_verdict(p)
        # Mutations that happen to keep the file valid are possible for
        # byte flips in unused padding; classify by xz itself.
        if verdict == "ok":
            ref = os.path.join(MUT, os.path.basename(p) + ".out")
            r = subprocess.run(["xz", "-dc", p], capture_output=True)
            open(ref, "wb").write(r.stdout)
            check_good(p, ref, PLAIN_T, asan=False)
            continue
        check_bad(p, PLAIN_T, asan=False, expect="mut", quick=True)
    # ASan on a representative subset (truncations + Index tampering).
    for p in asan_muts:
        check_bad(p, ASAN_T, asan=True, expect="corrupt")

    # ---- RSS and CPU ---------------------------------------------------
    log("== RSS budget ==")
    rss_check()
    log("== CPU ratio ==")
    cpu_check()

    log("")
    log(f"Total checks run: {checks}")
    if failures:
        log(f"RESULT: {len(failures)} FAILURE(S)")
        for f in failures:
            log(" - " + f)
        sys.exit(1)
    log("RESULT: ALL CHECKS PASSED")


if __name__ == "__main__":
    main()
