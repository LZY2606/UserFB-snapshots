#!/usr/bin/env python3
"""Time ninja on a generated build graph with a very wide final link step.

Usage:
  python3 misc/fanin_bench.py NINJA_BINARY [--objs N] [--libs N] [--dir DIR]
                              [--runs N] [-- extra ninja args]

The graph looks like a large generated project: --objs object steps spread over
many output directories, --libs archive steps that each take a slice of the
objects, and one final link step that consumes every object and archive.
By default each run is a dry run (-n) from a clean tree, so only ninja's own
work is measured.  Prints wall/CPU time per run and the last run's -d stats.
"""

import argparse
import os
import resource
import shutil
import subprocess
import sys
import tempfile
import time


def write_manifest(root, objs, libs):
    lines = [
        'rule cc',
        '  command = touch $out',
        '',
        'rule ar',
        '  command = touch $out',
        '',
        'rule link',
        '  command = touch $out',
        '',
        'rule gen',
        '  command = touch $out',
        '',
        'build gen/config.h: gen',
        'build codegen: phony gen/config.h',
        '',
    ]
    names = ['obj/d%02d/part_%06d.o' % (i % 61, i) for i in range(objs)]
    for n in names:
        lines.append('build %s: cc || codegen' % n)
    archives = []
    per = max(1, objs // max(1, libs))
    for k in range(libs):
        a = 'lib/libpart%03d.a' % k
        archives.append(a)
        lines.append('build %s: ar %s' % (a, ' '.join(names[k * per:(k + 1) * per])))
    lines.append('build bin/app: link %s %s' % (' '.join(names), ' '.join(archives)))
    lines.append('default bin/app')
    os.makedirs(root, exist_ok=True)
    with open(os.path.join(root, 'build.ninja'), 'w') as f:
        f.write('\n'.join(lines) + '\n')


def main():
    argv = sys.argv[1:]
    extra = []
    if '--' in argv:
        extra = argv[argv.index('--') + 1:]
        argv = argv[:argv.index('--')]
    ap = argparse.ArgumentParser()
    ap.add_argument('ninja')
    ap.add_argument('--objs', type=int, default=20000)
    ap.add_argument('--libs', type=int, default=40)
    ap.add_argument('--runs', type=int, default=3)
    ap.add_argument('--dir')
    a = ap.parse_args(argv)
    ninja = os.path.abspath(a.ninja)
    root = a.dir or tempfile.mkdtemp(prefix='ninja-fanin-')
    write_manifest(root, a.objs, a.libs)
    args = extra or ['-n']
    out = ''
    for i in range(a.runs):
        before = resource.getrusage(resource.RUSAGE_CHILDREN)
        t = time.monotonic()
        out = subprocess.run([ninja, '-d', 'stats'] + args, cwd=root,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True).stdout
        wall = time.monotonic() - t
        after = resource.getrusage(resource.RUSAGE_CHILDREN)
        cpu = (after.ru_utime - before.ru_utime) + (after.ru_stime - before.ru_stime)
        print('run #%d: %.3fs wall, %.3fs cpu' % (i + 1, wall, cpu))
    lines = out.splitlines()
    start = next((k for k, l in enumerate(lines) if l.startswith('metric')), len(lines))
    print('\n'.join(lines[start:]))
    if not a.dir:
        shutil.rmtree(root)


if __name__ == '__main__':
    main()
