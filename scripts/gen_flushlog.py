#!/usr/bin/env python3
"""Write a synthetic gateway flush log for svbts.

Every record is one flush of one sensor: u32 n followed by n little-endian
int32 samples (scaled readings, e.g. centi-degrees or raw ADC counts).
"""
import random
import struct
import sys


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "flush.log"
    total = int(sys.argv[2]) if len(sys.argv) > 2 else 1_000_000
    rng = random.Random(20261121)
    sensors = [rng.randint(-40_000, 90_000) for _ in range(96)]
    written = 0
    with open(out, "wb") as f:
        while written < total:
            s = rng.randrange(len(sensors))
            n = min(rng.randint(6, 48), total - written)
            v = sensors[s]
            vals = []
            for _ in range(n):
                v += int(rng.gauss(0, 90))
                v = max(-2_000_000, min(2_000_000, v))
                vals.append(v)
            sensors[s] = v
            f.write(struct.pack("<I", n))
            f.write(struct.pack("<%di" % n, *vals))
            written += n


if __name__ == "__main__":
    main()
