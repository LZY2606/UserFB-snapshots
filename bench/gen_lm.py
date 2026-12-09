#!/usr/bin/env python3
"""Generate a synthetic but well-formed backoff ARPA model plus the text it was
counted from.  Deterministic for a given --seed."""
import argparse, math, random, sys


def corpus(rng, vocab, sentences, phrases):
    weights = [1.0 / (i + 1) ** 1.05 for i in range(len(vocab))]
    cum = []
    acc = 0.0
    for w in weights:
        acc += w
        cum.append(acc)
    import bisect
    def draw():
        return vocab[bisect.bisect_left(cum, rng.random() * acc)]
    stock = [[draw() for _ in range(rng.randint(3, 9))] for _ in range(phrases)]
    out = []
    for _ in range(sentences):
        n = rng.randint(6, 40)
        s = []
        while len(s) < n:
            if rng.random() < 0.35:
                s.extend(stock[int(len(stock) * rng.random() ** 2)])
            else:
                s.append(draw())
        out.append(s[:n])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--vocab', type=int, default=20000)
    ap.add_argument('--sentences', type=int, default=40000)
    ap.add_argument('--phrases', type=int, default=3000)
    ap.add_argument('--order', type=int, default=5)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--arpa', required=True)
    ap.add_argument('--text', help='also write the training sentences here')
    a = ap.parse_args()
    rng = random.Random(a.seed)
    vocab = ['w%d' % i for i in range(a.vocab)]
    rng.shuffle(vocab)
    sents = corpus(rng, vocab, a.sentences, a.phrases)
    if a.text:
        with open(a.text, 'w') as f:
            for s in sents:
                f.write(' '.join(s) + '\n')
    counts = [dict() for _ in range(a.order + 1)]
    for s in sents:
        toks = ['<s>'] + s + ['</s>']
        for n in range(1, a.order + 1):
            c = counts[n]
            for i in range(len(toks) - n + 1):
                g = tuple(toks[i:i + n])
                c[g] = c.get(g, 0) + 1
    total = sum(counts[1].values())
    counts[1].setdefault(('<unk>',), 0)
    # contexts that have extensions get a backoff
    has_ext = [set() for _ in range(a.order + 1)]
    for n in range(2, a.order + 1):
        for g in counts[n]:
            has_ext[n - 1].add(g[:-1])
    with open(a.arpa, 'w') as f:
        f.write('\n\\data\\\n')
        for n in range(1, a.order + 1):
            f.write('ngram %d=%d\n' % (n, len(counts[n])))
        for n in range(1, a.order + 1):
            f.write('\n\\%d-grams:\n' % n)
            c = counts[n]
            lower = counts[n - 1] if n > 1 else None
            for g in sorted(c):
                k = c[g]
                if n == 1:
                    if g[0] == '<s>':
                        p = -99.0
                    elif g[0] == '<unk>':
                        p = -6.5
                    else:
                        p = math.log10(k / total)
                else:
                    ctx = lower.get(g[:-1], k)
                    p = math.log10(max(k - 0.6, 0.1) / (ctx + 1.0))
                line = '%.6f\t%s' % (p, ' '.join(g))
                if n < a.order and g in has_ext[n]:
                    h = (sum(map(len, g)) * 7 + k) % 23
                    line += '\t%.6f' % (-0.05 - 0.03 * h)
                f.write(line + '\n')
        f.write('\n\\end\\\n')

if __name__ == '__main__':
    main()
