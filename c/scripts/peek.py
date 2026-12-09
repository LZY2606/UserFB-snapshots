#!/usr/bin/env python3
"""Print per-record extrema of a miniWeather output.bin (stdlib only)."""
import struct, sys, array

def records(path):
    with open(path, 'rb') as f:
        data = f.read()
    off = 0
    while off < len(data):
        nx, nz = struct.unpack_from('<ii', data, off); off += 8
        (t,) = struct.unpack_from('<d', data, off); off += 8
        n = nx * nz
        fields = []
        for _ in range(4):
            a = array.array('d'); a.frombytes(data[off:off + 8 * n]); off += 8 * n
            fields.append(a)
        yield nx, nz, t, fields

if __name__ == '__main__':
    path = sys.argv[1] if len(sys.argv) > 1 else 'output.bin'
    for nx, nz, t, (dens, u, w, th) in records(path):
        print('t=%8.2f  nx=%d nz=%d  max|dens|=%.4e  max|u|=%.4e  max|w|=%.4e  max|theta|=%.4e'
              % (t, nx, nz, max(map(abs, dens)), max(map(abs, u)), max(map(abs, w)), max(map(abs, th))))
