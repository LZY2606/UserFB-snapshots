#!/usr/bin/env python3
"""Replay damaged / repacked ADTS streams through the faad CLI.

usage: python3 utils/adts_replay/replay.py [--faad PATH] [--asan]

Without --faad the CLI is built from this checkout into a temporary
directory (cmake, Release).  Every variant is derived from
sample_st48.aac and compared frame by frame against the decode of the
untouched file.
"""
import argparse
import hashlib
import os
import random
import resource
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def frames_of(data):
    out, i = [], 0
    while i + 7 <= len(data):
        fl = ((data[i + 3] & 3) << 11) | (data[i + 4] << 3) | (data[i + 5] >> 5)
        out.append(bytes(data[i:i + fl]))
        i += fl
    return out


def set_len(fr, n):
    b = bytearray(fr)
    b[3] = (b[3] & 0xFC) | ((n >> 11) & 3)
    b[4] = (n >> 3) & 0xFF
    b[5] = (b[5] & 0x1F) | ((n & 7) << 5)
    return bytes(b)


def pack(frs):
    body = b"".join(f[7:] for f in frs)
    h = bytearray(frs[0][:7])
    h[6] = (h[6] & 0xFC) | (len(frs) - 1)
    return set_len(bytes(h) + body, 7 + len(body))


def variants(frs):
    rng = random.Random(2024)
    n = len(frs)
    out = []
    # several raw data blocks per ADTS frame (valid stream)
    parts, i = [], 0
    while i < n:
        parts.append(pack(frs[i:i + 4]))
        i += 4
    out.append(("packed4", b"".join(parts), [True] * n, True))
    # a few frames cut short
    st = [True] * n
    parts = []
    for i, f in enumerate(frs):
        if i % 50 == 25:
            st[i] = False
            f = f[:7 + (len(f) - 7) // 2]
        parts.append(f)
    out.append(("truncated", b"".join(parts), st, False))
    # random bytes between frames
    parts = []
    for i, f in enumerate(frs):
        parts.append(f)
        if i % 60 == 30:
            parts.append(bytes(rng.getrandbits(8) for _ in range(rng.randrange(500, 4000))))
    out.append(("junk", b"".join(parts), [True] * n, False))
    return out


def run(exe, inp, outp):
    if os.path.exists(outp):
        os.unlink(outp)
    r0 = resource.getrusage(resource.RUSAGE_CHILDREN)
    p = subprocess.run([exe, "-q", "-f", "2", "-o", outp, inp],
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    r1 = resource.getrusage(resource.RUSAGE_CHILDREN)
    cpu = r1.ru_utime - r0.ru_utime + r1.ru_stime - r0.ru_stime
    raw = open(outp, "rb").read() if os.path.exists(outp) else b""
    return p.returncode, p.stderr.decode("latin-1"), raw, cpu


def hashes(raw, bs):
    return [hashlib.sha1(raw[i:i + bs]).digest() for i in range(0, len(raw) - len(raw) % bs, bs)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--faad")
    ap.add_argument("--asan", action="store_true", help="build with -fsanitize=address,undefined")
    a = ap.parse_args()
    work = tempfile.mkdtemp(prefix="adts-replay-")
    exe = a.faad
    if not exe:
        bdir = os.path.join(work, "build")
        flags = "-O1 -g -fsanitize=address,undefined" if a.asan else ""
        subprocess.check_call(["cmake", "-S", ROOT, "-B", bdir, "-DCMAKE_BUILD_TYPE=Release",
                               "-DCMAKE_C_FLAGS=" + flags], stdout=subprocess.DEVNULL)
        subprocess.check_call(["cmake", "--build", bdir, "--target", "faad_cli", "-j4"],
                              stdout=subprocess.DEVNULL)
        exe = os.path.join(bdir, "faad")
    src = os.path.join(HERE, "sample_st48.aac")
    frs = frames_of(open(src, "rb").read())
    _, _, ref, ccpu = run(exe, src, os.path.join(work, "ref.raw"))
    bs = len(ref) // len(frs)
    href = hashes(ref, bs)
    print("reference: %d frames, %d bytes/frame, cpu %.3fs" % (len(frs), bs, ccpu))
    for name, data, st, valid in variants(frs):
        inp = os.path.join(work, name + ".aac")
        open(inp, "wb").write(data)
        rc, err, raw, cpu = run(exe, inp, os.path.join(work, name + ".raw"))
        got = hashes(raw, bs)
        need = [k for k in range(len(frs)) if st[k] and (k == 0 or st[k - 1])]
        j = miss = 0
        for k in need:
            j0 = j
            while j < len(got) and got[j] != href[k]:
                j += 1
            if j >= len(got):
                miss += 1
                j = j0
            else:
                j += 1
        san = sum(1 for l in err.splitlines() if "runtime error" in l or "AddressSanitizer" in l)
        print("%-10s rc=%d frames_out=%d/%d  expected_identical=%d  mismatched=%d  sanitizer=%d  cpu=%.3fs (x%.2f)%s"
              % (name, rc, len(got), len(frs), len(need), miss, san, cpu, cpu / max(ccpu, 1e-3),
                 "  (valid stream, must equal reference)" if valid else ""))


if __name__ == "__main__":
    sys.exit(main())
