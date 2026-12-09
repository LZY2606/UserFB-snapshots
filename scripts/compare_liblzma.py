#!/usr/bin/env python3
"""Decode a few generated LZMA2 samples with lzma-rs (tools/lzma2-probe) and with
liblzma (Python's lzma module), and report where they disagree and how fast each is.

usage: python3 scripts/compare_liblzma.py PROBE_BINARY
"""
import lzma, os, random, subprocess, sys, tempfile, time

PROBE = sys.argv[1]
FILTERS = [{"id": lzma.FILTER_LZMA2, "dict_size": 64 << 20}]


def liblzma(data):
    try:
        d = lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=FILTERS)
        out = d.decompress(data)
        return out if d.eof else None
    except lzma.LZMAError:
        return None


def fnv(d):
    h = 0xcbf29ce484222325
    for b in d:
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    return h


def samples(rnd):
    words = [bytes("".join(rnd.choice("abcdefghijklmnopqrstuvwxyz") for _ in range(rnd.randint(2, 9))), "ascii") for _ in range(2000)]
    logs = bytearray()
    while len(logs) < 1_000_000:
        logs += b"2026-12-%02d %02d:%02d:%02d INFO svc-%d req=%08x %s\n" % (
            rnd.randint(1, 28), rnd.randint(0, 23), rnd.randint(0, 59), rnd.randint(0, 59),
            rnd.randint(1, 9), rnd.getrandbits(32), b" ".join(rnd.choice(words) for _ in range(rnd.randint(3, 12))))
    recs = [b'{"id":%d,"name":"%s","enabled":true}\n' % (k, rnd.choice(words)) for k in range(40)]
    rec = bytearray()
    while len(rec) < 4_000_000:
        rec += recs[rnd.randrange(40)] * rnd.randint(1, 30)
    return {"logs": bytes(logs), "records": bytes(rec)}


def main():
    rnd = random.Random(1)
    tmp = tempfile.mkdtemp(prefix="lzma2-compare-")
    plain = samples(rnd)
    files = {}
    for name, d in plain.items():
        files[name] = lzma.compress(d, format=lzma.FORMAT_RAW, filters=[{"id": lzma.FILTER_LZMA2, "preset": 6}])
    # two kinds of damage we have seen from the upstream producer
    c = bytearray(files["logs"])
    first_payload = 6  # control + 2 size bytes + 2 packed bytes + props
    c[first_payload] ^= 0x5A
    files["logs_bad_first_byte"] = bytes(c)
    c = bytearray(files["logs"])
    ps = (c[3] << 8 | c[4]) + 1
    c[first_payload + ps:first_payload + ps] = b"\x00\x00"
    ps += 2
    c[3], c[4] = (ps - 1) >> 8, (ps - 1) & 255
    files["logs_padded_chunk"] = bytes(c)

    paths = {}
    for name, data in files.items():
        p = os.path.join(tmp, name + ".lz2")
        with open(p, "wb") as f:
            f.write(data)
        paths[name] = p

    print("== lzma-rs vs liblzma ==")
    out = subprocess.run([PROBE, "check"] + list(paths.values()), capture_output=True, text=True, check=True).stdout.splitlines()
    for (name, data), line in zip(files.items(), out):
        ref = liblzma(data)
        parts = line.split("\t")
        ours = "error" if parts[1] == "ERR" else "ok %s bytes" % parts[2]
        theirs = "error" if ref is None else "ok %d bytes" % len(ref)
        same = (ref is None and parts[1] == "ERR") or (ref is not None and parts[1] == "OK" and int(parts[2]) == len(ref) and int(parts[3], 16) == fnv(ref))
        print("%-22s lzma-rs: %-18s liblzma: %-18s %s" % (name, ours, theirs, "same" if same else "DIFFERENT"))

    print("== decode cost (3 passes) ==")
    for name in ("logs", "records"):
        cmd = [PROBE, "bench", "3", paths[name]]
        if os.path.exists("/usr/bin/time") and sys.platform == "darwin":
            r = subprocess.run(["/usr/bin/time", "-l"] + cmd, capture_output=True, text=True, check=True)
            instr = [l.split()[0] for l in r.stderr.splitlines() if "instructions retired" in l]
            user = [l.split()[2] for l in r.stderr.splitlines() if " user " in l]
            print("%-8s lzma-rs: %s s user, %s instructions retired" % (name, user[0] if user else "?", instr[0] if instr else "?"))
        else:
            t = time.process_time(); subprocess.run(cmd, check=True, capture_output=True)
            print("%-8s lzma-rs: %.2f s" % (name, time.process_time() - t))
        t = time.process_time()
        for _ in range(3):
            liblzma(files[name])
        print("%-8s liblzma: %.2f s user (in-process)" % (name, time.process_time() - t))


if __name__ == "__main__":
    main()
