"""Generate a dictionary export like the one our word-break service rebuilds
every night: mixed Thai / Latin entries in arbitrary (export) order, one
"word<TAB>id" per line.

usage: python3 make_words.py COUNT SEED OUTFILE
"""
import random
import sys


def main():
    count, seed, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    rnd = random.Random(seed)
    latin = [chr(c) for c in range(0x61, 0x7B)]
    thai = [chr(c) for c in list(range(0x0E01, 0x0E3B)) + list(range(0x0E40, 0x0E4F))
            if c not in (0x0E05, 0x0E20, 0x0E45)]
    words = set()
    while len(words) < count:
        alphabet = thai if rnd.random() < 0.5 else latin
        words.add("".join(rnd.choice(alphabet) for _ in range(rnd.randint(3, 14))))
    words = list(words)
    rnd.shuffle(words)
    with open(out, "w", encoding="utf-8") as f:
        for i, w in enumerate(words):
            f.write(f"{w}\t{i}\n")


if __name__ == "__main__":
    main()
