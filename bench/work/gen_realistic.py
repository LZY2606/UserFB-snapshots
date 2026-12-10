#!/usr/bin/env python3 -I
"""Realistic ~5MB dirty corpus: many one-off long tokens, min-count prunes most."""
import random, os
W = os.path.dirname(__file__)
rng = random.Random(11)
core = ["".join(rng.choice("abcdefghijklmnopqrstuvwxyz") for _ in range(rng.randint(3, 9)))
        for _ in range(8000)]
seps = [" ", "\t", "  ", " \t ", "\r\n"]
with open(os.path.join(W, "realistic.txt"), "wb") as f:
    left = 900000
    while left > 0:
        n = min(left, rng.randint(1, 45))
        parts = []
        for _ in range(n):
            if rng.random() < 0.45:
                parts.append(rng.choice(core))          # recurring -> survives min-count
            else:
                parts.append("id" + "".join(rng.choice("0123456789abcdef") for _ in range(rng.randint(10, 48))))
        f.write((seps[rng.randrange(len(seps))].join(parts) + "\n").encode())
        left -= n
print("realistic corpus written")
