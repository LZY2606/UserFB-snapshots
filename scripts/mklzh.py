#!/usr/bin/env python3
"""Small LHA archive writer: -lh0-/-lh5-/-lh6-/-lh7- with level 0/1/2 headers.

Library use: member(...), archive(...).  CLI:
  mklzh.py out.lzh [-m lh5|lh6|lh7|lh0] [-l 0|1|2] [-b codes_per_block] file...
"""
import heapq, struct, sys, os, time

METHODS = {"lh5": (13, 14, 4), "lh6": (15, 16, 5), "lh7": (16, 17, 5)}  # dicbit, np, pbit
NC, NT, TBIT, CBIT = 510, 19, 5, 9

_CRC = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    _CRC.append(c)


def crc16(data, crc=0):
    t = _CRC
    for b in data:
        crc = (crc >> 8) ^ t[(crc ^ b) & 0xFF]
    return crc


class BitWriter:
    def __init__(self):
        self.out = bytearray(); self.acc = 0; self.n = 0

    def put(self, nbits, val):
        if nbits == 0:
            return
        self.acc = (self.acc << nbits) | (val & ((1 << nbits) - 1)); self.n += nbits
        while self.n >= 8:
            self.n -= 8
            self.out.append((self.acc >> self.n) & 0xFF)
        self.acc &= (1 << self.n) - 1

    def flush(self):
        if self.n:
            self.out.append((self.acc << (8 - self.n)) & 0xFF)
            self.acc = 0; self.n = 0
        return bytes(self.out)


def huff_lengths(freq, limit=16):
    syms = [i for i, f in enumerate(freq) if f]
    lens = [0] * len(freq)
    if len(syms) <= 1:
        return lens, (syms[0] if syms else 0)
    f = list(freq)
    while True:
        h = [(f[s], s, None) for s in syms]
        heapq.heapify(h); cnt = len(freq)
        parent = {}
        while len(h) > 1:
            a = heapq.heappop(h); b = heapq.heappop(h)
            node = cnt; cnt += 1
            parent[a[1]] = node; parent[b[1]] = node
            heapq.heappush(h, (a[0] + b[0], node, None))
        root = h[0][1]
        ok = True
        for s in syms:
            d = 0; x = s
            while x != root:
                x = parent[x]; d += 1
            lens[s] = d
            if d > limit:
                ok = False
        if ok:
            return lens, None
        f = [(x + 1) // 2 if x else 0 for x in f]
        f = [max(x, 1) if freq[i] else 0 for i, x in enumerate(f)]


def canon_codes(lens):
    maxl = max(lens) if lens else 0
    bl = [0] * (maxl + 2)
    for l in lens:
        if l:
            bl[l] += 1
    code = 0; nxt = [0] * (maxl + 2)
    for b in range(1, maxl + 1):
        code = (code + bl[b - 1]) << 1 if b > 1 else 0
        nxt[b] = code
    codes = [0] * len(lens)
    for s, l in enumerate(lens):
        if l:
            codes[s] = nxt[l]; nxt[l] += 1
    return codes


def write_len_value(bw, k):
    if k <= 6:
        bw.put(3, k)
    else:
        bw.put(3, 7)
        for _ in range(k - 7):
            bw.put(1, 1)
        bw.put(1, 0)


def write_pt_len(bw, lens, n_total, nbit, special):
    n = n_total
    while n > 0 and lens[n - 1] == 0:
        n -= 1
    bw.put(nbit, n)
    i = 0
    while i < n:
        k = lens[i]; i += 1
        write_len_value(bw, k)
        if i == special:
            while i < 6 and i < n and lens[i] == 0:
                i += 1
            bw.put(2, i - 3)


def c_len_runs(clen):
    n = NC
    while n > 0 and clen[n - 1] == 0:
        n -= 1
    items = []  # (ptsym, extra_bits, extra_val)
    i = 0
    while i < n:
        k = clen[i]; i += 1
        if k == 0:
            count = 1
            while i < n and clen[i] == 0:
                i += 1; count += 1
            if count <= 2:
                items += [(0, 0, 0)] * count
            elif count <= 18:
                items.append((1, 4, count - 3))
            elif count == 19:
                items.append((0, 0, 0)); items.append((1, 4, 15))
            else:
                while count > 0:
                    c = min(count, 20 + 511)
                    if c < 20:
                        if c <= 2:
                            items += [(0, 0, 0)] * c
                        else:
                            items.append((1, 4, c - 3))
                    else:
                        items.append((2, CBIT, c - 20))
                    count -= c
        else:
            items.append((k + 2, 0, 0))
    return n, items


def encode_block(bw, syms, np_, pbit):
    """syms: list of (code, offset or None)."""
    cfreq = [0] * NC; pfreq = [0] * np_
    for c, off in syms:
        cfreq[c] += 1
        if off is not None:
            pfreq[off.bit_length()] += 1
    bw.put(16, len(syms))
    clen, cone = huff_lengths(cfreq)
    if cone is not None:
        bw.put(TBIT, 0); bw.put(TBIT, 0); bw.put(CBIT, 0); bw.put(CBIT, cone)
        ccodes = None
    else:
        n, items = c_len_runs(clen)
        tfreq = [0] * NT
        for s, _, _ in items:
            tfreq[s] += 1
        tlen, tone = huff_lengths(tfreq)
        if tone is not None:
            bw.put(TBIT, 0); bw.put(TBIT, tone); tcodes = None
        else:
            write_pt_len(bw, tlen, NT, TBIT, 3); tcodes = canon_codes(tlen)
        bw.put(CBIT, n)
        for s, eb, ev in items:
            if tcodes is not None:
                bw.put(tlen[s], tcodes[s])
            bw.put(eb, ev)
        ccodes = canon_codes(clen)
    plen, pone = huff_lengths(pfreq)
    if pone is not None:
        bw.put(pbit, 0); bw.put(pbit, pone); pcodes = None
    else:
        write_pt_len(bw, plen, np_, pbit, -1); pcodes = canon_codes(plen)
    for c, off in syms:
        if ccodes is not None:
            bw.put(clen[c], ccodes[c])
        if off is not None:
            b = off.bit_length()
            if pcodes is not None:
                bw.put(plen[b], pcodes[b])
            if b > 1:
                bw.put(b - 1, off)


def lz77(data, dicbit, chain=16, maxlen=256):
    wsize = 1 << dicbit
    head = {}; prev = {}
    out = []; i = 0; n = len(data)
    mv = memoryview(data)
    while i < n:
        best = 0; bdist = 0
        if i + 3 <= n:
            key = data[i:i + 3]
            cand = head.get(key); depth = 0
            lim = min(maxlen, n - i)
            while cand is not None and depth < chain and i - cand <= wsize - 1:
                if data[cand + best:cand + best + 1] == data[i + best:i + best + 1]:
                    l = 3
                    while l < lim and data[cand + l] == data[i + l]:
                        l += 1
                    if l > best:
                        best = l; bdist = i - cand
                        if l == lim:
                            break
                cand = prev.get(cand); depth += 1
        if best >= 3:
            out.append((256 + best - 3, bdist - 1))
            end = i + best
            while i < end:
                if i + 3 <= n:
                    k = data[i:i + 3]
                    p = head.get(k)
                    if p is not None:
                        prev[i] = p
                    head[k] = i
                i += 1
        else:
            out.append((data[i], None))
            if i + 3 <= n:
                k = data[i:i + 3]
                p = head.get(k)
                if p is not None:
                    prev[i] = p
                head[k] = i
            i += 1
        if len(prev) > 4 * wsize:
            lo = i - wsize
            prev = {k: v for k, v in prev.items() if k >= lo}
    return out


def compress(data, method="lh5", block=16384, chain=16, sizes=None):
    dicbit, np_, pbit = METHODS[method]
    syms = lz77(data, dicbit, chain)
    bw = BitWriter()
    pos = 0; bi = 0
    while pos < len(syms):
        bs = sizes[bi % len(sizes)] if sizes else block
        bs = max(1, min(bs, 65535))
        encode_block(bw, syms[pos:pos + bs], np_, pbit)
        pos += bs; bi += 1
    return bw.flush()


def header(level, method, comp, orig, crc, name, os_type=b"U", ext=None, mtime=0x3a2b1c00):
    """ext: list of (type, bytes) extra extended headers for level 1/2."""
    m = ("-%s-" % method).encode()
    name = name.encode() if isinstance(name, str) else name
    ext = list(ext or [])
    if level == 0:
        body = m + struct.pack("<IIIBB", comp, orig, mtime, 0x20, 0) + bytes([len(name)]) + name + struct.pack("<H", crc)
        return bytes([len(body), sum(body) & 0xFF]) + body
    if level == 1:
        chain = b""
        sizes = [1 + len(d) + 2 for t, d in ext]
        for idx, (t, d) in enumerate(ext):
            nxt = sizes[idx + 1] if idx + 1 < len(ext) else 0
            chain += bytes([t]) + d + struct.pack("<H", nxt)
        first = sizes[0] if ext else 0
        body = m + struct.pack("<IIIBB", comp + len(chain), orig, mtime, 0x20, 1) + bytes([len(name)]) + name + struct.pack("<H", crc) + os_type + struct.pack("<H", first)
        return bytes([len(body), sum(body) & 0xFF]) + body + chain
    if level == 2:
        ext = [(0x01, name)] + ext
        chain = b""
        sizes = [1 + len(d) + 2 for t, d in ext]
        for idx, (t, d) in enumerate(ext):
            nxt = sizes[idx + 1] if idx + 1 < len(ext) else 0
            chain += bytes([t]) + d + struct.pack("<H", nxt)
        hl = 24 + 2 + len(chain)
        fixed = struct.pack("<H", hl) + m + struct.pack("<IIIBBH", comp, orig, mtime, 0x20, 2, crc) + os_type + struct.pack("<H", sizes[0])
        return fixed + chain
    raise ValueError(level)


def member(data, method="lh5", level=2, name="data.bin", block=16384, sizes=None, ext=None, chain=16):
    payload = data if method == "lh0" else compress(data, method, block, chain, sizes)
    return header(level, method, len(payload), len(data), crc16(data), name, ext=ext) + payload


def archive(members):
    return b"".join(members) + b"\x00"


if __name__ == "__main__":
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("out"); ap.add_argument("files", nargs="+")
    ap.add_argument("-m", default="lh5"); ap.add_argument("-l", type=int, default=2)
    ap.add_argument("-b", type=int, default=16384)
    a = ap.parse_args()
    ms = []
    for f in a.files:
        ms.append(member(open(f, "rb").read(), a.m, a.l, os.path.basename(f), a.b))
    open(a.out, "wb").write(archive(ms))
