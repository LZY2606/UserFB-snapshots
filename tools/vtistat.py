#!/usr/bin/env python3
"""Summarise openLBMflow .vti frames: total mass, centre of the dense phase,
largest velocity magnitude.  usage: vtistat.py <output dir>"""
import glob, os, re, sys


def arrays(path):
    txt = open(path).read()
    ext = re.search(r'WholeExtent="0 (\d+) 0 (\d+) 0 (\d+)"', txt)
    dims = [int(v) + 1 for v in ext.groups()]
    out = {}
    for m in re.finditer(r'<DataArray[^>]*Name="(\w+)"[^>]*>(.*?)</DataArray>', txt, re.S):
        out[m.group(1)] = [float(v) for v in m.group(2).split()]
    return dims, out


def main(d):
    frames = sorted(glob.glob(os.path.join(d, '*.vti')))
    if not frames:
        print('no frames in', d)
        return 1
    for f in frames:
        (nx, ny, nz), a = arrays(f)
        rho = a.get('Density', [])
        vel = a.get('Velocity', [])
        if not rho:
            continue
        cut = 0.5 * (max(rho) + min(rho))
        sw = sx = sy = sz = 0.0
        i = 0
        for z in range(nz):
            for y in range(ny):
                for x in range(nx):
                    w = rho[i] - cut if rho[i] > cut else 0.0
                    sw += w; sx += w * x; sy += w * y; sz += w * z
                    i += 1
        umax = 0.0
        for k in range(0, len(vel), 3):
            umax = max(umax, (vel[k] ** 2 + vel[k + 1] ** 2 + vel[k + 2] ** 2) ** 0.5)
        print('%s  mass=%.4f  drop centre=(%.3f, %.3f, %.3f)  max|u|=%.4e  rho=[%.4f, %.4f]' % (
            os.path.basename(f), sum(rho), sx / sw, sy / sw, sz / sw, umax, min(rho), max(rho)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'output'))
