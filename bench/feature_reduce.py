"""特征统计里的归约，单线程 CPU 时间对照 numpy。

    bash tools/build_inplace.sh && python3 bench/feature_reduce.py
"""
import os, sys, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import numpy as np
import numexpr as ne

ne.set_num_threads(1)
rng = np.random.default_rng(7)
X = rng.random((3000, 1500))                     # 行 = 样本，列 = 特征（C 顺序）
Xf = np.asfortranarray(rng.random((1500, 3000)))  # 列存储导出的同类矩阵
K = (rng.random((2500, 1600)) * 1000).astype(np.int64)
L = rng.random((500000, 4))
cases = [
    ('sum(X, axis=0)', dict(X=X), lambda: X.sum(axis=0)),
    ('max(X, axis=0)', dict(X=X), lambda: X.max(axis=0)),
    ('sum(K, axis=0)', dict(K=K), lambda: K.sum(axis=0)),
    ('sum(Xf, axis=1)', dict(Xf=Xf), lambda: Xf.sum(axis=1)),
    ('sum(X, axis=1)', dict(X=X), lambda: X.sum(axis=1)),
    ('sum(L, axis=0)', dict(L=L), lambda: L.sum(axis=0)),
]

def cpu_ms(f, reps=7):
    f()
    ts = []
    for _ in range(reps):
        t0 = time.process_time(); f(); ts.append(time.process_time() - t0)
    return sorted(ts)[reps // 2] * 1e3

print('%-18s %12s %12s %8s' % ('expression', 'numexpr ms', 'numpy ms', 'ratio'))
for ex, d, npf in cases:
    a = cpu_ms(lambda: ne.evaluate(ex, local_dict=d))
    b = cpu_ms(npf)
    print('%-18s %12.2f %12.2f %8.2f' % (ex, a, b, a / b))
