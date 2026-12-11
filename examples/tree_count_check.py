"""
Error bars versus forest size, and memory use of the chunked mode
=================================================================

Fits one large forest on a small regression problem, splits its trees into
many disjoint smaller forests, and prints the average (uncalibrated) variance
estimate for each forest size next to the estimate from all trees together.
Then reports the traced peak memory of a memory-constrained call for two
training-set sizes.

Run from the repository root::

    python examples/tree_count_check.py
"""
import copy
import tracemalloc

import numpy as np
from sklearn.ensemble import BaggingRegressor, RandomForestRegressor
from sklearn.tree import DecisionTreeRegressor

import forestci as fci


def tree_count_table():
    rng = np.random.default_rng(7)
    n_train, n_test, total = 80, 30, 2400
    X = rng.normal(size=(n_train, 4))
    y = X[:, 0] + 0.5 * X[:, 1] ** 2 + rng.normal(size=n_train)
    X_test = rng.normal(size=(n_test, 4))
    forest = RandomForestRegressor(
        n_estimators=total, min_samples_leaf=3, random_state=3, n_jobs=2
    ).fit(X, y)
    inbag = fci.calc_inbag(n_train, forest)
    full = fci.random_forest_error(
        forest, X.shape, X_test, inbag=inbag, calibrate=False
    )
    print("all %d trees: mean variance estimate %.5f" % (total, full.mean()))
    for n_trees in (8, 16, 40, 120):
        means = []
        for start in range(0, total, n_trees):
            idx = np.arange(start, start + n_trees)
            small = copy.copy(forest)
            small.estimators_ = [forest.estimators_[i] for i in idx]
            small.n_estimators = n_trees
            est = fci.random_forest_error(
                small, X.shape, X_test, inbag=inbag[:, idx], calibrate=False
            )
            means.append(est.mean())
        print(
            "%4d trees x %3d forests: average estimate %.5f (%.2fx)"
            % (n_trees, len(means), np.mean(means), np.mean(means) / full.mean())
        )


def chunked_memory(n_train, n_trees=200, memory_limit=1):
    rng = np.random.default_rng(11)
    X = rng.normal(size=(n_train, 4))
    y = X[:, 0] + rng.normal(size=n_train)
    X_test = rng.normal(size=(40, 4))
    bagger = BaggingRegressor(
        DecisionTreeRegressor(max_depth=6), n_estimators=n_trees,
        max_samples=256, random_state=5,
    ).fit(X, y)
    inbag = np.column_stack(
        [np.bincount(s, minlength=n_train) for s in bagger.estimators_samples_]
    ).astype(float)
    np.random.seed(0)
    tracemalloc.start()
    tracemalloc.reset_peak()
    fci.random_forest_error(
        bagger, X.shape, X_test, inbag=inbag, calibrate=True,
        memory_constrained=True, memory_limit=memory_limit,
    )
    peak = tracemalloc.get_traced_memory()[1]
    tracemalloc.stop()
    print(
        "n_train=%6d, %d trees, memory_limit=%s MB: traced peak %.1f MiB"
        % (n_train, n_trees, memory_limit, peak / 2**20)
    )


if __name__ == "__main__":
    tree_count_table()
    for n in (5000, 30000):
        chunked_memory(n)
