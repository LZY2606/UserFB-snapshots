#!/usr/bin/env python3
# Dev-only helper: reverse-map h264bsd CAVLC packed coeff_token tables
# into (ncClass, T, T1) -> (code bits, length) for the test bit writer.
import re, sys

SRC = "/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/src/h264bsd_cavlc.c"
txt = open(SRC).read()

def table(name):
    m = re.search(r"static const u16 %s\[\d+\] = \{(.*?)\};" % re.escape(name), txt, re.S)
    body = m.group(1)
    vals = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", body)]
    return vals

# Each lookup: (tableName, indexBits, ncClass)
lookups = [
    ("coeffToken0_0", 6, 0), ("coeffToken0_1", 10, 0),
    ("coeffToken0_2", 6, 0), ("coeffToken0_3", 5, 0),
    ("coeffToken2_0", 6, 1), ("coeffToken2_1", 9, 1), ("coeffToken2_2", 10, 1),
    ("coeffToken4_0", 6, 2), ("coeffToken4_1", 10, 2),
    ("coeffToken8", 6, 3),
    ("coeffTokenMinus1_0", 3, -1), ("coeffTokenMinus1_1", 8, -1),
]

# Special-case literal decodes in DecodeCoeffToken (bits>=0x8000 branches)
# nc<2: bits>=0x8000 -> value=0x0001 meaning code "1" (len1, T=0,T1=0)
# nc<4: bits>=0x8000 -> bits&0x4000 ? 0x0002 : 0x0822
#   0x0002: LENGTH=2, T=(2>>11)=0,T1=(2>>5)&0x3f=0 -> code? top2 bits of window:
#   bits>=0x8000 and bit14 (0x4000) set -> prefix "11" -> code "11" len2 -> (T0,T1=0) for nc2..3?
#   0x0822: len=2, T=(0x0822>>11)=1, T1=(0x0822>>5)&0x3f = (0x41)&0x3f=1 -> (T=1,T1=1), code "10"
results = {}
def add(nc, T, T1, code, L, src):
    key = (nc, T, T1)
    # keep shortest / first
    if key not in results or L < results[key][1]:
        results[key] = (code, L, src)

add(0, 0, 0, 0b1, 1, "special")
add(1, 0, 0, 0b11, 2, "special")
add(1, 1, 1, 0b10, 2, "special")
add(-1, 0, 0, 0b1, 1, "minus1 special?")

for name, ibits, nc in lookups:
    vals = table(name)
    for i, e in enumerate(vals):
        if e == 0:
            continue
        L = e & 0x1F
        T = (e >> 11) & 0x1F
        T1 = (e >> 5) & 0x3F
        if L == 0 or L > 16:
            continue
        # codeword = top L bits of the index window. Index i is the top
        # `ibits` bits of the 16-bit show (except _2 tables whose index is
        # shifted, handled by caller indexing); for these tables the array
        # index equals the sliced prefix value.
        if name.endswith("_2") and name.startswith("coeffToken0"):
            # index used as (bits>>2)-8; the table index i corresponds to
            # (bits>>2) = i+8 -> top 14 bits value (i+8); code = top L
            prefix = i + 8
            code = prefix >> (14 - L) if L <= 14 else prefix
        elif name == "coeffToken2_2":
            # indexed bits>>2 (top14) directly, array size 128 but index
            # range 0..? bits>>2 up to 0x3fff; table has 128 entries ->
            # reached only for bits<0x200 => bits>>2 < 128.
            code = i >> (14 - L) if L <= 14 else i
        else:
            code = i >> (ibits - L) if L <= ibits else i
        add(nc, T, T1, code, L, name)

# Print compact C table grouped by nc class for T 0..16, T1 0..3
for nc in [-1, 0, 1, 2, 3]:
    print(f"/* nC class {nc} */")
    for T in range(0, 17):
        row = []
        for T1 in range(0, 4):
            r = results.get((nc, T, T1))
            if r:
                code, L, src = r
                row.append(f"{{{code},{L}}}")
            else:
                row.append("{0,0}")
        print(f"  T={T:2d}: " + " ".join(row))
