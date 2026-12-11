#!/usr/bin/env python3
"""Build the upload samples used by check_uploads.sh. usage: mksamples.py <qoaconv> <outdir>
Two clean recordings are synthesised and encoded with qoaconv; three files are copies of
them as they arrived from the upload queue (cut short, re-muxed, damaged in transit)."""
import math, os, random, struct, subprocess, sys, tempfile

conv, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
tmp = tempfile.mkdtemp()


def wav(path, ch, rate, n, seed):
    rnd = random.Random(seed)
    f = [rnd.uniform(100, 2500) for _ in range(ch)]
    d = bytearray()
    for i in range(n):
        for c in range(ch):
            v = 9000 * math.sin(2 * math.pi * f[c] * i / rate) + rnd.gauss(0, 500)
            d += struct.pack('<h', max(-32768, min(32767, int(v))))
    hdr = b'RIFF' + struct.pack('<I', 36 + len(d)) + b'WAVEfmt ' + struct.pack(
        '<IHHIIHH', 16, 1, ch, rate, rate * ch * 2, ch * 2, 16) + b'data' + struct.pack('<I', len(d))
    open(path, 'wb').write(hdr + d)


def encode(name, ch, rate, n, seed):
    w = os.path.join(tmp, name + '.wav')
    wav(w, ch, rate, n, seed)
    q = os.path.join(tmp, name + '.qoa')
    subprocess.run([conv, w, q], check=True, capture_output=True)
    return bytearray(open(q, 'rb').read())


def frame_offsets(b):
    offs, p = [], 8
    while p + 8 <= len(b):
        offs.append(p)
        p += int.from_bytes(b[p + 6:p + 8], 'big')
    return offs


talk = encode('talk', 1, 22050, 4 * 5120 + 900, 1)
music = encode('music', 2, 44100, 20 * 5120, 2)

open(os.path.join(out, 'talk_ok.qoa'), 'wb').write(talk)
open(os.path.join(out, 'talk_cut.qoa'), 'wb').write(talk[:len(talk) * 3 // 5])

m = bytearray(music)
off = frame_offsets(m)[12]
m[off + 1:off + 4] = (48000).to_bytes(3, 'big')          # re-muxed tail with another rate
open(os.path.join(out, 'music_remux.qoa'), 'wb').write(m)

m = bytearray(music)
off = frame_offsets(m)[3]
m[off + 16:off + 24] = b'\x7f\xf0' * 4                    # damaged LMS weights, left channel
open(os.path.join(out, 'music_damaged.qoa'), 'wb').write(m)

# a ~3 minute stereo take: the same 20 full frames back to back
n = int.from_bytes(music[4:8], 'big') * 72
open(os.path.join(out, 'long_take.qoa'), 'wb').write(b'qoaf' + n.to_bytes(4, 'big') + bytes(music[8:]) * 72)
