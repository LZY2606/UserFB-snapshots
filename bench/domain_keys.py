"""Snapshot-service style workload: rule keys are application objects.

Compares building/updating an immutables.Map against doing the same with a
plain dict, once with int keys and once with application key objects.

    bash bench/build_inplace.sh && python3 bench/domain_keys.py
"""
import dataclasses
import sys
import time

sys.path.insert(0, __import__('os').path.dirname(
    __import__('os').path.dirname(__import__('os').path.abspath(__file__))))

import immutables  # noqa: E402
from immutables import Map  # noqa: E402


@dataclasses.dataclass(frozen=True)
class RuleKey:
    tenant: str
    name: str
    version: int


class CIName:
    """Case-insensitive rule name."""
    __slots__ = ('name', '_folded')

    def __init__(self, name):
        self.name = name
        self._folded = name.casefold()

    def __hash__(self):
        return hash(('ci', self._folded))

    def __eq__(self, other):
        return isinstance(other, CIName) and self._folded == other._folded


def make_keys(kind, n):
    if kind == 'int':
        return [i * 2654435761 % (1 << 61) for i in range(n)]
    if kind == 'RuleKey':
        return [RuleKey('t%d' % (i % 37), 'rule-%d' % i, i % 5)
                for i in range(n)]
    return [CIName('Rule-%d-X' % i) for i in range(n)]


def best(fn, reps=5):
    out = []
    for _ in range(reps):
        t = time.process_time()
        fn()
        out.append(time.process_time() - t)
    return min(out)


def workloads(keys):
    src = {k: i for i, k in enumerate(keys)}
    half = keys[: len(keys) // 2]
    other = Map({k: -1 for k in keys[len(keys) // 2:]})
    base = Map({k: 0 for k in half})

    def map_from_dict():
        Map(src)

    def dict_from_dict():
        {k: v for k, v in src.items()}

    def map_mutate():
        with Map().mutate() as mm:
            for k, v in src.items():
                mm[k] = v
            mm.finish()

    def dict_assign():
        d = {}
        for k, v in src.items():
            d[k] = v

    def map_set_chain():
        m = Map()
        for k in half:
            m = m.set(k, 1)

    def dict_set_chain():
        d = {}
        for k in half:
            d[k] = 1

    def map_merge():
        base.update(other)

    def dict_merge():
        d = {k: 0 for k in half}
        d.update({k: -1 for k in keys[len(keys) // 2:]})

    return [
        ('Map(dict)', map_from_dict, dict_from_dict, len(keys)),
        ('mutate batch write', map_mutate, dict_assign, len(keys)),
        ('set chain', map_set_chain, dict_set_chain, len(half)),
        ('update(Map)', map_merge, dict_merge, len(keys) - len(half)),
    ]


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 40000
    print('immutables', immutables.__version__, 'impl:', Map.__module__)
    res = {}
    for kind in ('int', 'RuleKey', 'CIName'):
        keys = make_keys(kind, n)
        for name, mfn, dfn, cnt in workloads(keys):
            res[kind, name] = (best(mfn) / cnt * 1e6, best(dfn) / cnt * 1e6)
    names = [w[0] for w in workloads(make_keys('int', 8))]
    print('%-20s %-8s %10s %10s' % ('workload', 'keys', 'Map us/key',
                                     'dict us/key'))
    for name in names:
        for kind in ('int', 'RuleKey', 'CIName'):
            tm, td = res[kind, name]
            print('%-20s %-8s %10.3f %10.3f' % (name, kind, tm, td))
    print()
    print('extra cost per key of object keys over int keys:')
    for name in names:
        for kind in ('RuleKey', 'CIName'):
            em = res[kind, name][0] - res['int', name][0]
            ed = res[kind, name][1] - res['int', name][1]
            print('%-20s %-8s Map +%.3f us   dict +%.3f us   (%.1fx)' % (
                name, kind, em, ed, em / ed if ed > 0 else float('nan')))


if __name__ == '__main__':
    main()
