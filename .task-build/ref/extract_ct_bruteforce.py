#!/usr/bin/env python3
# Dev-only: brute-force the exact coeff_token codeword for each
# (ncClass, TotalCoeff, TrailingOnes) by reimplementing h264bsd's
# DecodeCoeffToken table lookup over the parsed packed tables.
import re

SRC = "/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/src/h264bsd_cavlc.c"
txt = open(SRC).read()

def table(name):
    m = re.search(r"static const u16 %s\[\d+\] = \{(.*?)\};" % re.escape(name), txt, re.S)
    return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", m.group(1))]

T = {n: table(n) for n in [
    "coeffToken0_0","coeffToken0_1","coeffToken0_2","coeffToken0_3",
    "coeffToken2_0","coeffToken2_1","coeffToken2_2",
    "coeffToken4_0","coeffToken4_1","coeffToken8",
    "coeffTokenMinus1_0","coeffTokenMinus1_1"]}

def decode_token(bits16, nc):
    """Mirror DecodeCoeffToken; returns (T,T1,L) or None. nc=-1 is chroma DC."""
    if nc == -1:
        e = T["coeffTokenMinus1_0"][bits16 >> 13]
        if not e:
            e = T["coeffTokenMinus1_1"][bits16 >> 8]
    elif nc < 2:
        if bits16 >= 0x8000:
            e = 0x0001
        elif bits16 >= 0x0C00:
            e = T["coeffToken0_0"][bits16 >> 10]
        elif bits16 >= 0x0100:
            e = T["coeffToken0_1"][bits16 >> 6]
        elif bits16 >= 0x0020:
            e = T["coeffToken0_2"][(bits16 >> 2) - 8]
        else:
            e = T["coeffToken0_3"][bits16]
    elif nc < 4:
        if bits16 >= 0x8000:
            e = (bits16 & 0x4000) and 0x0002 or 0x0822
        elif bits16 >= 0x1000:
            e = T["coeffToken2_0"][bits16 >> 10]
        elif bits16 >= 0x0200:
            e = T["coeffToken2_1"][bits16 >> 7]
        else:
            e = T["coeffToken2_2"][bits16 >> 2]
    elif nc < 8:
        e = T["coeffToken4_0"][bits16 >> 10]
        if not e:
            e = T["coeffToken4_1"][bits16 >> 6]
    elif nc <= 16:
        e = T["coeffToken8"][bits16 >> 10]
    else:  # nc == -1
        e = T["coeffTokenMinus1_0"][bits16 >> 13]
        if not e:
            e = T["coeffTokenMinus1_1"][bits16 >> 8]
    if not e:
        return None
    L = e & 0x1F
    tt = (e >> 11) & 0x1F
    t1 = (e >> 5) & 0x3F
    return (tt, t1, L)

def find_code(nc, wantT, wantT1):
    for L in range(1, 17):
        for code in range(1 << L):
            # place code at the top of the 16-bit window; trailing bits 0
            bits = code << (16 - L)
            r = decode_token(bits, nc)
            if r and r[0] == wantT and r[1] == wantT1 and r[2] == L:
                return (code, L)
    return None

# nc class passed to encoder: use representative nc values
classes = [(-1, "DC"), (0, "nC0-1"), (2, "nC2-3"), (4, "nC4-7"), (8, "nC8-16")]
out = []
for nc, label in classes:
    out.append(f"/* {label} (nc={nc}) */")
    for tt in range(0, 17):
        cells = []
        for t1 in range(0, 4):
            r = find_code(nc, tt, t1)
            if r:
                code, L = r
                cells.append(f"{{0x{code:X},{L}}}")
            else:
                cells.append("{0,0}")
        out.append(f"  {{ {tt:2d}, " + ", ".join(cells) + " },")
open("/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/.task-build/ref/ct_table.txt","w").write("\n".join(out))
print("\n".join(out[:40]))
