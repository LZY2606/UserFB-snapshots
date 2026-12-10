#!/usr/bin/env python3 -I
"""Large-vocab stress corpus to check RSS scaling (many distinct long tokens)."""
import random, os
W = os.path.dirname(__file__)
rng = random.Random(7)
# ~2M words, very large distinct vocabulary, long tokens (IDs/URLs-like), dirty separators
vocab = ["".join(rng.choice("abcdefghijklmnopqrstuvwxyz0123456789") for _ in range(rng.randint(8, 40)))
         for _ in range(250000)]
common = ["the","quick","brown","fox","jumps","over","lazy","dog"]
def tok():
    return rng.choice(common) if rng.random() < 0.35 else rng.choice(vocab)
seps = [" ", "\t", "   ", " \t "]
with open(os.path.join(W, "stress.txt"), "wb") as f:
    left = 2000000
    while left > 0:
        n = min(left, rng.randint(1, 50))
        line = seps[rng.randrange(len(seps))].join(tok() for _ in range(n))
        f.write((line + "\n").encode())
        left -= n
print("stress corpus written")
