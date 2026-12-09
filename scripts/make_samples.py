#!/usr/bin/env python3
"""Write the sample archives used by scripts/repro.sh into <dir>."""
import os, random, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mklzh  # noqa: E402

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
r = random.Random(2011)
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")

# A few MB of source text interleaved with binary noise and long runs.
src = b"".join(open(os.path.join(root, d, f), "rb").read()
               for d in ("lib", "src") for f in sorted(os.listdir(os.path.join(root, d))) if f.endswith(".c"))
parts = []
while sum(map(len, parts)) < 3_000_000:
    k = r.random()
    if k < 0.55:
        o = r.randrange(len(src) - 16000); parts.append(src[o:o + r.randrange(1000, 16000)])
    elif k < 0.75:
        parts.append(bytes(r.getrandbits(8) for _ in range(r.randrange(200, 3000))))
    else:
        parts.append(b"\0" * r.randrange(2000, 30000))
data = b"".join(parts)
open(os.path.join(out, "sample_lh7.lzh"), "wb").write(mklzh.archive([mklzh.member(data, "lh7", 2, "sample.dat")]))
small = src[:20000]
open(os.path.join(out, "small_lh5.lzh"), "wb").write(mklzh.archive([mklzh.member(small, "lh5", 1, "small.c")]))

# Two damaged archives reported by users.
d = src[:4000]
pl = mklzh.compress(d, "lh5")
h = bytearray(mklzh.header(2, "lh5", len(pl), len(d), mklzh.crc16(d), "x",
                           ext=[(0x02, b"incoming" * 20), (0x01, b"report.txt")]))
o = 24; offs = []
while True:
    L = struct.unpack_from("<H", h, o)[0]; offs.append(o)
    if L == 0:
        break
    o += L
struct.pack_into("<H", h, offs[-2], struct.unpack_from("<H", h, offs[-2])[0] + 60)
open(os.path.join(out, "user_report1.lzh"), "wb").write(mklzh.archive([bytes(h) + pl]))

bw = mklzh.BitWriter()
bw.put(16, 1)
bw.put(5, 24)
for i in range(24):
    mklzh.write_len_value(bw, 1 if i in (0, 1) else 0)
    if i == 2:
        bw.put(2, 0)
bw.put(9, 0); bw.put(9, 65)
bw.put(4, 0); bw.put(4, 0)
pl = bw.flush()
open(os.path.join(out, "user_report2.lzh"), "wb").write(
    mklzh.archive([mklzh.header(1, "lh5", len(pl), 1, mklzh.crc16(b"A"), "a.txt") + pl]))
