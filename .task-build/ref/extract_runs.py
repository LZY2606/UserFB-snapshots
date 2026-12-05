#!/usr/bin/env python3
# Dev-only: brute-force exact CAVLC total_zeros / run_before codewords
# by reimplementing h264bsd's decoders over the parsed packed tables.
import re

SRC = "/Users/lzy/pro/UserFB/workspace/Z20057/attempts/20261205T160017898482Z/repo/src/h264bsd_cavlc.c"
txt = open(SRC).read()

def u16tab(name):
    m = re.search(r"static const u16 %s\[\d+\] = \{(.*?)\};" % re.escape(name), txt, re.S)
    return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", m.group(1))]

def u8tab(name):
    m = re.search(r"static const u8 %s\[\d+\] = \{(.*?)\};" % re.escape(name), txt, re.S)
    return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", m.group(1))]

TZ = {n: u8tab(n) for n in [f"totalZeros_{i}" for i in range(2, 15)]}
RB = {n: u8tab(n) for n in ["runBefore_1","runBefore_2","runBefore_3","runBefore_4","runBefore_5","runBefore_6"]}

def dec_totalzeros(bits9, tc, chroma):
    if not chroma:
        if tc == 1:
            v = TZ["totalZeros_1_0"][bits9 >> 4] if False else None
        # (tables totalZeros_1_0 / _1 have distinct names)
    return None

# Parse the two special case-1 tables explicitly
TZ10 = u8tab("totalZeros_1_0"); TZ11 = u8tab("totalZeros_1_1")

def tz_decode(bits, tc, chroma):
    if not chroma:
        if tc == 1:
            v = TZ10[bits >> 4]
            if not v: v = TZ11[bits]
        elif tc == 2: v = TZ["totalZeros_2"][bits >> 3]
        elif tc == 3: v = TZ["totalZeros_3"][bits >> 3]
        elif tc == 4: v = TZ["totalZeros_4"][bits >> 4]
        elif tc == 5: v = TZ["totalZeros_5"][bits >> 4]
        elif tc == 6: v = TZ["totalZeros_6"][bits >> 3]
        elif tc == 7: v = TZ["totalZeros_7"][bits >> 3]
        elif tc == 8: v = TZ["totalZeros_8"][bits >> 3]
        elif tc == 9: v = TZ["totalZeros_9"][bits >> 3]
        elif tc == 10: v = TZ["totalZeros_10"][bits >> 4]
        elif tc == 11: v = TZ["totalZeros_11"][bits >> 5]
        elif tc == 12: v = TZ["totalZeros_12"][bits >> 5]
        elif tc == 13: v = TZ["totalZeros_13"][bits >> 6]
        elif tc == 14: v = TZ["totalZeros_14"][bits >> 7]
        else:
            v = 0x11 if (bits >> 8) else 0x01
        if not v: return None
        info = (v >> 4) & 0xF; L = v & 0xF
        return (info, L)
    else:
        b = bits >> 6
        if b > 3: v = 0x01
        elif tc == 3: v = 0x11
        elif b > 1: v = 0x12
        elif tc == 2: v = 0x22
        elif b: v = 0x23
        else: v = 0x33
        info = (v >> 4) & 0xF; L = v & 0xF
        return (info, L)

def rb_decode(bits11, zl):
    if zl == 1: v = RB["runBefore_1"][bits11 >> 10]
    elif zl == 2: v = RB["runBefore_2"][bits11 >> 9]
    elif zl == 3: v = RB["runBefore_3"][bits11 >> 9]
    elif zl == 4: v = RB["runBefore_4"][bits11 >> 8]
    elif zl == 5: v = RB["runBefore_5"][bits11 >> 8]
    elif zl == 6: v = RB["runBefore_6"][bits11 >> 8]
    else:
        v = 0
        if bits11 >= 0x100: v = ((7-(bits11>>8))<<4)+0x3
        elif bits11 >= 0x80: v = 0x74
        elif bits11 >= 0x40: v = 0x85
        elif bits11 >= 0x20: v = 0x96
        elif bits11 >= 0x10: v = 0xa7
        elif bits11 >= 0x8: v = 0xb8
        elif bits11 >= 0x4: v = 0xc9
        elif bits11 >= 0x2: v = 0xdA
        elif bits11: v = 0xeB
        if ((v >> 4) & 0xF) > zl: v = 0
    if not v: return None
    info = (v >> 4) & 0xF; L = v & 0xF
    return (info, L)

def find(dec, wantInfo, maxL, windowBits):
    for L in range(1, maxL+1):
        for code in range(1 << L):
            bits = code << (windowBits - L)
            r = dec(bits)
            if r and r[0] == wantInfo and r[1] == L:
                return (code, L)
    return None

print("== totalZeros (luma/AC, 16-coeff sets) ==")
tzmap = {}
for tc in range(1, 16):
    for z in range(0, 16):
        r = find(lambda b, tc=tc: tz_decode(b, tc, False), z, 9, 9)
        tzmap[(tc,z)] = r
        if z <= 6 or (tc <= 4):
            print(f"tc={tc:2d} z={z:2d}: {r}")
print("== totalZeros chromaDC (4-coeff) ==")
for tc in range(1, 4):
    for z in range(0, 4-tc+1):
        r = find(lambda b, tc=tc: tz_decode(b, tc, True), z, 4, 9)
        print(f"tc={tc} z={z}: {r}")
print("== runBefore ==")
rbmap = {}
for zl in range(1, 16):
    for run in range(0, zl+1):
        r = find(lambda b, zl=zl: rb_decode(b, zl), run, 11, 11)
        rbmap[(zl,run)] = r
        if zl <= 6 or run <= 3:
            print(f"zl={zl:2d} run={run:2d}: {r}")
