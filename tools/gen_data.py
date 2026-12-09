#!/usr/bin/env python3
"""Write a whitespace separated regression table (header line, response column "y").

usage: gen_data.py ROWS COLS OUT [--seed N] [--scale S] [--shift C]

The response follows a smooth nonlinear signal in the first five columns plus
unit Gaussian noise; the remaining columns are pure noise. --scale multiplies
the response, --shift adds a constant to it.
"""
import argparse
import math
import random

ap = argparse.ArgumentParser()
ap.add_argument("rows", type=int)
ap.add_argument("cols", type=int)
ap.add_argument("out")
ap.add_argument("--seed", type=int, default=1)
ap.add_argument("--scale", type=float, default=1.0)
ap.add_argument("--shift", type=float, default=0.0)
a = ap.parse_args()

rng = random.Random(a.seed)
with open(a.out, "w") as f:
    f.write(" ".join(["y"] + ["x%d" % j for j in range(a.cols)]) + "\n")
    for _ in range(a.rows):
        x = [round(rng.random(), 4) for _ in range(a.cols)]
        y = (10 * math.sin(math.pi * x[0] * x[1]) + 20 * (x[2] - 0.5) ** 2
             + 10 * x[3] + 5 * x[4] + rng.gauss(0, 1))
        y = y * a.scale + a.shift
        f.write(repr(y) + " " + " ".join("%.4f" % v for v in x) + "\n")
