#!/usr/bin/env python3
"""Build mahotas' C++ extensions in place without meson.

Usage: python3 tools/build_inplace.py [-j N] [--force]

Compiles every extension listed below next to its sources (mahotas/*.so,
mahotas/features/*.so) so that ``import mahotas`` works from the source tree.
Only rebuilds an extension when one of its sources (or a header) is newer than
the built module, unless --force is given.
"""
import argparse
import glob
import os
import subprocess
import sys
import sysconfig
from concurrent.futures import ThreadPoolExecutor

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

EXTENSIONS = {
    'mahotas/_bbox': ['mahotas/_bbox.cpp'],
    'mahotas/_center_of_mass': ['mahotas/_center_of_mass.cpp'],
    'mahotas/_convex': ['mahotas/_convex.cpp'],
    'mahotas/_convolve': ['mahotas/_convolve.cpp', 'mahotas/_filters.cpp'],
    'mahotas/_distance': ['mahotas/_distance.cpp'],
    'mahotas/_histogram': ['mahotas/_histogram.cpp'],
    'mahotas/_interpolate': ['mahotas/_interpolate.cpp', 'mahotas/_filters.cpp'],
    'mahotas/_labeled': ['mahotas/_labeled.cpp', 'mahotas/_filters.cpp'],
    'mahotas/_morph': ['mahotas/_morph.cpp', 'mahotas/_filters.cpp'],
    'mahotas/_thin': ['mahotas/_thin.cpp'],
    'mahotas/features/_lbp': ['mahotas/features/_lbp.cpp'],
    'mahotas/features/_surf': ['mahotas/features/_surf.cpp'],
    'mahotas/features/_texture': ['mahotas/features/_texture.cpp', 'mahotas/_filters.cpp'],
    'mahotas/features/_zernike': ['mahotas/features/_zernike.cpp'],
}


def headers():
    pats = ['mahotas/*.h', 'mahotas/*.hpp', 'mahotas/numpypp/*.hpp', 'mahotas/features/*.h', 'mahotas/features/*.hpp']
    out = []
    for p in pats:
        out.extend(glob.glob(os.path.join(ROOT, p)))
    return out


def build_one(target, sources, force):
    suffix = sysconfig.get_config_var('EXT_SUFFIX')
    out = os.path.join(ROOT, target + suffix)
    srcs = [os.path.join(ROOT, s) for s in sources]
    if not force and os.path.exists(out):
        newest = max(os.path.getmtime(p) for p in srcs + headers())
        if newest <= os.path.getmtime(out):
            return target, 'up-to-date', ''
    cxx = os.environ.get('CXX', 'c++')
    cmd = [cxx, '-O2', '-std=c++17', '-fPIC', '-shared',
           '-DNPY_NO_DEPRECATED_API=NPY_1_7_API_VERSION',
           '-DPY_ARRAY_UNIQUE_SYMBOL=Mahotas_PyArray_API_Symbol',
           '-I', sysconfig.get_paths()['include'],
           '-I', np.get_include(),
           ] + srcs + ['-o', out]
    if sys.platform == 'darwin':
        cmd[1:1] = ['-undefined', 'dynamic_lookup']
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        return target, 'FAILED', r.stderr
    return target, 'built', ''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('-j', type=int, default=4)
    ap.add_argument('--force', action='store_true')
    args = ap.parse_args()
    failed = False
    with ThreadPoolExecutor(max_workers=max(1, args.j)) as ex:
        for target, status, err in ex.map(lambda kv: build_one(kv[0], kv[1], args.force), EXTENSIONS.items()):
            print(f'{status:10s} {target}')
            if err:
                failed = True
                sys.stderr.write(err)
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
