#!/usr/bin/env python3
"""Turn sentences into decoder-style n-best lists: each source sentence yields
a group of hypotheses that differ from one another by a few local edits and are then emitted in
(pseudo) score order.  Deterministic for a given --seed."""
import argparse, random


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--text', required=True, help='sentences to start from')
    ap.add_argument('--groups', type=int, default=300)
    ap.add_argument('--size', type=int, default=100, help='hypotheses per group')
    ap.add_argument('--oov', type=float, default=0.01)
    ap.add_argument('--seed', type=int, default=7)
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    with open(a.text) as f:
        sents = [l.split() for l in f if len(l.split()) >= 12]
    words = sorted({w for s in sents[:5000] for w in s})
    with open(a.out, 'w') as out:
        for _ in range(a.groups):
            base = list(rng.choice(sents))
            if rng.random() < 0.5:
                base += rng.choice(sents)[: rng.randint(4, 20)]
            hyps = [base]
            while len(hyps) < a.size:
                child = list(rng.choice(hyps))
                for _ in range(rng.choice((1, 1, 2, 2, 3))):
                    pos = rng.randrange(len(child))
                    r = rng.random()
                    if r < 0.6:
                        child[pos] = rng.choice(words)
                    elif r < 0.8 and len(child) > 8:
                        del child[pos]
                    else:
                        child.insert(pos, rng.choice(words))
                    if rng.random() < a.oov:
                        child.insert(rng.randrange(len(child)), 'oov%d' % rng.randint(0, 999))
                hyps.append(child)
            order = list(range(len(hyps)))
            rng.shuffle(order)
            for i in order:
                out.write(' '.join(hyps[i]) + '\n')

if __name__ == '__main__':
    main()
