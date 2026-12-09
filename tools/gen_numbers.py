#!/usr/bin/env python3
"""Writes the sample number files used by tools/run.sh.

Each output line is "<d|f> <text>": d is parsed as double, f as float.
The files mimic what our exporters write: shortest round-trip values,
full exact expansions of stored values, and values that sit exactly on
(or within a few units of the last digit from) the boundary between two
representable numbers.
"""
import random
import struct
import sys
from decimal import Decimal, getcontext

getcontext().prec = 2400


def d_from_bits(b):
    return struct.unpack('<d', struct.pack('<Q', b))[0]


def f_from_bits(b):
    return struct.unpack('<f', struct.pack('<I', b))[0]


def rand_double_bits(rng, lo_exp, hi_exp):
    return (rng.randint(lo_exp, hi_exp) << 52) | rng.getrandbits(52)


def rand_float_bits(rng, lo_exp, hi_exp):
    return (rng.randint(lo_exp, hi_exp) << 23) | rng.getrandbits(23)


def mid(lo, hi):
    return (Decimal(lo) + Decimal(hi)) / 2


def sci(d):
    return format(d, 'e')


def fixed(d):
    return format(d, 'f')


def perturb(d, digits, rng):
    s = format(d, '.%de' % (digits - 1))
    mant, exp = s.split('e')
    last = int(mant[-1])
    delta = rng.choice([-1, 1])
    if 0 < last + delta < 10:
        mant = mant[:-1] + str(last + delta)
    return mant + 'e' + exp


def gen(kind, n, rng):
    out = []
    for _ in range(n):
        if kind == 'short':
            if rng.random() < 0.8:
                out.append('d ' + repr(d_from_bits(rand_double_bits(rng, 900, 1150))))
            else:
                out.append('f ' + '%.9g' % f_from_bits(rand_float_bits(rng, 100, 160)))
        elif kind == 'exact':
            b = rand_double_bits(rng, 0, 1100) if rng.random() < 0.7 else rng.getrandbits(52)
            d = Decimal(d_from_bits(b))
            out.append('d ' + (sci(d) if rng.random() < 0.6 else fixed(d)))
        elif kind == 'halfway':
            r = rng.random()
            if r < 0.35:
                b = rng.getrandbits(52)          # subnormal neighbourhood
            elif r < 0.7:
                b = rand_double_bits(rng, 1, 300)
            else:
                b = rand_double_bits(rng, 300, 2045)
            m = mid(d_from_bits(b), d_from_bits(b + 1))
            out.append('d ' + (sci(m) if rng.random() < 0.7 else fixed(m)))
        elif kind == 'near':
            b = rand_double_bits(rng, 1, 2045) if rng.random() < 0.8 else rng.getrandbits(52)
            m = mid(d_from_bits(b), d_from_bits(b + 1))
            out.append('d ' + perturb(m, rng.randint(20, 60), rng))
        elif kind == 'float':
            b = rand_float_bits(rng, 1, 253) if rng.random() < 0.7 else rng.getrandbits(23)
            m = mid(Decimal(f_from_bits(b)), Decimal(f_from_bits(b + 1)))
            out.append('f ' + (sci(m) if rng.random() < 0.7 else perturb(m, rng.randint(20, 40), rng)))
        else:
            raise SystemExit('unknown kind ' + kind)
    return out


def main():
    if len(sys.argv) != 4:
        raise SystemExit('usage: gen_numbers.py <outdir> <seed> <count-per-kind>')
    outdir, seed, n = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    rng = random.Random(seed)
    for kind in ('short', 'exact', 'halfway', 'near', 'float'):
        with open('%s/%s.txt' % (outdir, kind), 'w') as f:
            f.write('\n'.join(gen(kind, n, rng)) + '\n')


if __name__ == '__main__':
    main()
