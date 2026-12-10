#!/usr/bin/env python3
"""Mutation fuzzer: emits mutated MAT files into an output directory."""
import os
import random
import struct
import sys
import zlib

random.seed(7777)
srcs, out, count = sys.argv[1], sys.argv[2], int(sys.argv[3])
os.makedirs(out, exist_ok=True)
data = [open(os.path.join(srcs, f), "rb").read() for f in os.listdir(srcs) if f.endswith(".mat")]
i = 0
while i < count:
    d = bytearray(random.choice(data))
    kind = random.choice(["flip", "trunc", "zero", "dup", "lenfield", "insert", "shrinktag"])
    if kind == "flip" and d:
        for _ in range(random.randint(1, 20)):
            d[random.randrange(len(d))] ^= 1 << random.randrange(8)
    elif kind == "trunc" and d:
        d = d[: random.randrange(1, len(d) + 1)]
    elif kind == "zero" and d:
        for _ in range(random.randint(1, 8)):
            p = random.randrange(len(d))
            d[p] = 0
    elif kind == "dup" and d:
        d = d + d[: random.randrange(0, min(len(d), 200))]
    elif kind == "insert" and d:
        p = random.randrange(len(d) + 1)
        d[p:p] = bytes(random.randrange(0, 256) for _ in range(random.randint(1, 64)))
    elif kind == "lenfield" and len(d) > 140:
        # corrupt a 4-byte length word in the v5 element region
        for _ in range(3):
            p = random.randrange(128, len(d) - 4)
            val = random.choice([0xFFFFFFFF, 0xFFFFFFF8, 0x80000000, 0x7FFFFFF0,
                                 0x40000000, 0, random.randrange(0, 0x100000)])
            struct.pack_into("<I", d, p, val)
    elif kind == "shrinktag" and len(d) > 140:
        p = random.randrange(128, len(d) - 4)
        struct.pack_into("<I", d, p, random.randrange(0, 16))
    open(os.path.join(out, f"m{i:05d}.mat"), "wb").write(bytes(d))
    i += 1
print("wrote", count, "mutations")
