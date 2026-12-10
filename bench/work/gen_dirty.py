#!/usr/bin/env python3 -I
"""Generate dirty corpora that exercise tokenizer edge cases."""
import os, random
W = os.path.join(os.path.dirname(__file__))
rng = random.Random(42)
vocab = ["".join(rng.choice("abcdefghijklmnopqrstuvwxyz") for _ in range(rng.randint(2, 10)))
         for _ in range(300)]
# include a few words repeated enough to survive min-count, plus rare junk
common = ["the", "quick", "brown", "fox", "jumps", "over", "lazy", "dog"]

def tok():
    return rng.choice(common) if rng.random() < 0.6 else rng.choice(vocab)

# 1: CRLF + tabs + multiple spaces + long tokens + very long line, WITH trailing newline
lines = []
for _ in range(400):
    n = rng.randint(1, 60)
    parts = []
    for _ in range(n):
        if rng.random() < 0.05:
            parts.append("x" * rng.randint(95, 200))   # truncation path
        else:
            parts.append(tok())
    sep = rng.choice([" ", "\t", "   ", " \t ", "\t\t"])
    lines.append(sep.join(parts))
with open(os.path.join(W, "dirty1.txt"), "wb") as f:
    f.write(("\r\n".join(lines) + "\r\n").encode())

# 2: NO trailing newline, last token unterminated
with open(os.path.join(W, "dirty2.txt"), "wb") as f:
    f.write((" ".join(tok() for _ in range(500))).encode())

# 3: file ending in newline then no more; empty-ish with only separators and CRs
with open(os.path.join(W, "dirty3.txt"), "wb") as f:
    f.write(b"   \t\t\r\n\r\n   the quick\r\n\r\n")

# 4: one gigantic line (no newline for a long stretch) then newline
with open(os.path.join(W, "dirty4.txt"), "wb") as f:
    f.write((" ".join(tok() for _ in range(20000))).encode())
    f.write(b"\n")

# 5: tokens around the 99/100 char boundary
with open(os.path.join(W, "dirty5.txt"), "wb") as f:
    for L in (98, 99, 100, 101, 150):
        line = " ".join(["y" * L] * 30 + common * 5)
        f.write((line + "\n").encode())

# 6: binary-ish bytes (high bytes) inside tokens
with open(os.path.join(W, "dirty6.txt"), "wb") as f:
    f.write(b"the quick\x80\x90 brown \xff fox\n" * 200)

print("dirty corpora written")
