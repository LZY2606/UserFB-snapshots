"""Run-length codec timings on mask-like bitarrays.

    bash tools/build_inplace.sh && python3 bench/rl_codec.py

Reports process CPU time of rl_encode() and rl_decode() for a few masks
with different run-length distributions, next to serialize()/deserialize()
of the same bitarray as a yardstick (raw bytes copy).
"""
import os
import random
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))

from bitarray import bitarray
from bitarray.util import rl_encode, rl_decode, serialize, deserialize


def mask(nbits, mean_run, seed, endian='big'):
    rng = random.Random(seed)
    a = bitarray(endian=endian)
    v = rng.random() < 0.5
    while len(a) < nbits:
        n = 1 + int(rng.expovariate(1.0 / mean_run))
        a.extend(bitarray([v]) * n if n < 64 else (bitarray('1') if v else bitarray('0')) * n)
        v = not v
    del a[nbits:]
    return a


def cpu(f, *args):
    t = time.process_time()
    r = f(*args)
    return time.process_time() - t, r


cases = [
    ('noisy      run~2    ', mask(1 << 21, 1, 1)),
    ('speckle    run~12   ', mask(1 << 22, 12, 2, 'little')),
    ('blocks     run~300  ', mask(1 << 23, 300, 3)),
]
print('%-22s %9s %10s %10s %10s %10s' % ('mask', 'bytes', 'rl_enc ms', 'rl_dec ms', 'ser ms', 'deser ms'))
for name, a in cases:
    te, enc = cpu(rl_encode, a)
    td, dec = cpu(rl_decode, enc, a.endian)
    assert dec == a
    ts, s = cpu(serialize, a)
    tds, _ = cpu(deserialize, s)
    print('%-22s %9d %10.1f %10.1f %10.2f %10.2f' % (name, len(enc), te * 1e3, td * 1e3, ts * 1e3, tds * 1e3))
