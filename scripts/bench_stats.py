#!/usr/bin/env python3
"""按窗口取 stats 的耗时回放。

生成一份固定随机种子的合成覆盖度 bigWig（两条染色体、各约 13 万个区间），
然后对同一段区域分别用不同的 nBins 调 stats()，与 values()/intervals() 取同一段数据的耗时对照。
用法: python3 scripts/bench_stats.py [--keep 输出.bw]
"""
import os, random, sys, tempfile, time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import pyBigWig


def make(path, seed=1223, covered=6_000_000):
    r = random.Random(seed)
    bw = pyBigWig.open(path, 'w')
    bw.addHeader([('chrA', 20_000_000), ('chrB', 8_000_000)], maxZooms=10)
    for ch in ('chrA', 'chrB'):
        pos, starts, ends, vals = 0, [], [], []
        while pos < covered:
            pos += r.randrange(0, 30)
            w = r.randrange(5, 60)
            starts.append(pos); ends.append(pos + w); vals.append(round(r.gammavariate(2.0, 3.0), 3))
            pos += w
        bw.addEntries([ch] * len(starts), starts, ends=ends, values=vals)
    bw.close()


def cpu(f):
    t = time.process_time(); f(); return time.process_time() - t


def main():
    keep = sys.argv[sys.argv.index('--keep') + 1] if '--keep' in sys.argv else None
    d = tempfile.mkdtemp(prefix='bwbench-')
    path = keep or os.path.join(d, 'cov.bw')
    make(path)
    bw = pyBigWig.open(path)
    s, e = 0, 5_000_000
    print('region chrA:%d-%d (%d bp)' % (s, e, e - s))
    print('  values()            cpu %.3f s' % cpu(lambda: bw.values('chrA', s, e, numpy=True)))
    print('  intervals()         cpu %.3f s' % cpu(lambda: bw.intervals('chrA', s, e)))
    for nb, exact in ((100, False), (2500, False), (2500, True), (20000, True)):
        t = cpu(lambda: bw.stats('chrA', s, e, nBins=nb, exact=exact))
        print('  stats nBins=%-6d exact=%-5s cpu %.3f s  (%.1f us/bin)' % (nb, exact, t, t / nb * 1e6))
    t = cpu(lambda: [bw.stats('chrB', i * 15000, i * 15000 + 10000, nBins=100, type='max') for i in range(200)])
    print('  200 regions x 100 bins (max)  cpu %.3f s' % t)
    bw.close()
    if not keep:
        os.remove(path); os.rmdir(d)


if __name__ == '__main__':
    main()
