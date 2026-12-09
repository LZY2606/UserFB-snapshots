#!/usr/bin/env python3
"""Deterministic synthetic corpus: Zipf-distributed tokens, one sentence per line."""
import argparse, bisect, random

def make_vocab(rng, n, minlen, maxlen):
    alpha = "abcdefghijklmnopqrstuvwxyz"
    seen, out = set(), []
    while len(out) < n:
        w = "".join(rng.choice(alpha) for _ in range(rng.randint(minlen, maxlen)))
        if w not in seen:
            seen.add(w); out.append(w)
    return out

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--words", type=int, default=600000)
    ap.add_argument("--vocab", type=int, default=80000)
    ap.add_argument("--zipf", type=float, default=1.05)
    ap.add_argument("--minlen", type=int, default=2)
    ap.add_argument("--maxlen", type=int, default=12)
    ap.add_argument("--line-min", type=int, default=5)
    ap.add_argument("--line-max", type=int, default=40)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    vocab = make_vocab(rng, a.vocab, a.minlen, a.maxlen)
    cum, s = [], 0.0
    for r in range(1, a.vocab + 1):
        s += 1.0 / (r ** a.zipf); cum.append(s)
    left = a.words
    with open(a.out, "w") as f:
        while left > 0:
            n = min(left, rng.randint(a.line_min, a.line_max))
            f.write(" ".join(vocab[bisect.bisect_left(cum, rng.random() * s)] for _ in range(n)) + "\n")
            left -= n

if __name__ == "__main__":
    main()
