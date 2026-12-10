"""Regression tests for the numerically stable linear kernel.

The linear (== L2) KernelCPD path used to evaluate segment costs through
kernel block sums, which cancels large absolute coordinates against the
small within-segment spread. Projected coordinates (several million metres,
millimetre noise) therefore produced spurious change points and broke
translation/scale invariance. These tests lock in the stable behaviour:

* the exact ``scripts/offset_repro.py`` scenario is invariant to global
  offsets and to the number-of-change-points mode;
* arbitrary translations, scales (with proportionally scaled penalty),
  mid-course large relocations and multi-dimensional inputs reach the
  exhaustive stable-DP optimum;
* the minimum segment length constraint is respected.

The reference DP here evaluates segment costs with NumPy's centered
variance (the same stable definition as ``ruptures.costs.CostL2``), so it
is an independent oracle for small signals.
"""

import numpy as np
import pytest

import ruptures as rpt


def _track(rng, n, seglen, step, sd):
    """Piecewise-constant track with Gaussian noise (same generator as
    scripts/offset_repro.py)."""
    x = np.empty(n)
    level, a = 0.0, 0
    while a < n:
        length = int(rng.integers(seglen // 2, seglen * 3 // 2))
        x[a : a + length] = level
        level += step * rng.choice([-1.0, 1.0]) * rng.uniform(0.6, 1.4)
        a += length
    return x + sd * rng.standard_normal(n)


def _stable_cost(signal, start, end):
    """Stable centered sum of squares for segment [start, end)."""
    segment = signal[start:end]
    return float(segment.var(axis=0).sum() * (end - start))


def _reference_kdp(signal, n_bkps, min_size):
    """Exhaustive optimal DP for exactly n_bkps change points."""
    n = signal.shape[0]
    inf = np.inf
    f = [[inf] * (n_bkps + 1) for _ in range(n + 1)]
    parent = [[-1] * (n_bkps + 1) for _ in range(n + 1)]
    f[0][0] = 0.0
    for t in range(1, n + 1):
        f[t][0] = _stable_cost(signal, 0, t)
        for k in range(1, n_bkps + 1):
            best, best_s = inf, -1
            for s in range(k * min_size, t - min_size + 1):
                candidate = f[s][k - 1] + _stable_cost(signal, s, t)
                if candidate < best:
                    best, best_s = candidate, s
            f[t][k] = best
            parent[t][k] = best_s
    bkps, cur, k = [], n, n_bkps
    while k > 0:
        s = parent[cur][k]
        assert s >= 0
        bkps.append(s)
        cur, k = s, k - 1
    return sorted(bkps) + [n], f[n][n_bkps]


def _reference_pelt(signal, penalty, min_size):
    """Exhaustive penalized DP (penalty paid once per segment, matching the
    KernelCPD penalty recurrence)."""
    n = signal.shape[0]
    f = [0.0] * (n + 1)
    parent = [0] * (n + 1)
    for t in range(1, n + 1):
        best, best_s = np.inf, 0
        candidates = [0] + list(range(min_size, t - min_size + 1))
        for s in candidates:
            candidate = f[s] + _stable_cost(signal, s, t) + penalty
            if candidate < best:
                best, best_s = candidate, s
        f[t], parent[t] = best, best_s
    bkps, cur = [], n
    while cur > 0:
        bkps.append(cur)
        cur = parent[cur]
    return bkps[::-1], f[n]


def _objective(signal, bkps, penalty=0.0):
    total = 0.0
    prev = 0
    for end in bkps:
        total += _stable_cost(signal, prev, end)
        prev = end
    return total + penalty * len(bkps)


def _linear(signal, min_size=3, **predict_kwargs):
    return (
        rpt.KernelCPD(kernel="linear", min_size=min_size)
        .fit(np.asarray(signal, dtype=np.float64))
        .predict(**predict_kwargs)
    )


# ---------------------------------------------------------------------------
# Exact scenario from scripts/offset_repro.py: local frame gives 17 points.
# ---------------------------------------------------------------------------
def test_offset_repro_scenario_invariant():
    rng = np.random.default_rng(7)
    local = _track(rng, 2000, 100, 0.03, 0.004)
    penalty = 2 * 3 * np.log(local.size) * 0.004**2 * 4

    ref_pen = _linear(local, min_size=3, pen=penalty)
    assert len(ref_pen) - 1 == 17

    for offset in (1.0e5, 1.0e6, 4.4e6):
        shifted = local + offset
        assert _linear(shifted, min_size=3, pen=penalty) == ref_pen
        k_result = _linear(shifted, min_size=3, n_bkps=len(ref_pen) - 1)
        k_local = _linear(local, min_size=3, n_bkps=len(ref_pen) - 1)
        assert k_result == k_local


@pytest.mark.parametrize("scale", [1.0e-3, 1.0e-6])
def test_scale_invariance_with_scaled_penalty(scale):
    rng = np.random.default_rng(11)
    local = _track(rng, 900, 120, 0.05, 0.004)
    penalty = 2 * 3 * np.log(local.size) * 0.004**2 * 4
    ref = _linear(local, min_size=3, pen=penalty)
    scaled = local * scale
    assert _linear(scaled, min_size=3, pen=penalty * scale**2) == ref


def test_large_relocation_multidim():
    rng = np.random.default_rng(23)
    n, d = 400, 3
    signal = np.empty((n, d))
    levels = np.array([512345.0, 4412345.0, 120.0])
    a = 0
    while a < n:
        length = int(rng.integers(40, 120))
        signal[a : a + length] = levels
        levels += rng.uniform(-0.05, 0.05, size=d)
        a += length
    # station relocation of tens-to-hundreds of kilometres at index 200
    signal[200:] += np.array([120000.0, -80000.0, 300.0])
    signal += rng.normal(0.0, [0.004, 0.004, 0.008], size=signal.shape)

    bkps = _linear(signal, min_size=5, n_bkps=2)
    assert bkps[-1] == n
    assert any(abs(b - 200) <= 5 for b in bkps[:-1]), bkps
    ref_bkps, ref_opt = _reference_kdp(signal, 2, 5)
    gap = abs(_objective(signal, bkps) - ref_opt) / max(abs(ref_opt), 1e-300)
    assert gap <= 1e-10


@pytest.mark.parametrize("n,d,offset,scale,min_size,mode,param", [
    (60, 1, 0.0, 1.0, 2, "k", 2),
    (80, 1, 4.4e6, 1.0, 3, "k", 3),
    (100, 3, 4.4e6, 1.0, 3, "k", 2),
    (70, 2, 1.0e6, 1.0e-3, 2, "k", 2),
    (90, 1, 4.4e6, 1.0, 2, "pen", 0.01),
    (110, 3, 4.4e6, 1.0e-6, 3, "pen", 1e-12),
    (120, 1, 1.0e9, 1.0, 5, "pen", 0.05),
])
def test_reaches_exhaustive_optimum(n, d, offset, scale, min_size, mode, param):
    rng = np.random.default_rng(100 + n + d)
    base = rng.normal(0.0, 0.01, size=(n, d))
    # a couple of clear regime shifts
    base[n // 3 :] += rng.uniform(-0.5, 0.5, size=d)
    base[2 * n // 3 :] += rng.uniform(-0.5, 0.5, size=d)
    signal = (base + offset) * scale

    if mode == "k":
        bkps = _linear(signal, min_size=min_size, n_bkps=param)
        _, opt = _reference_kdp(signal, param, min_size)
        obj = _objective(signal, bkps)
    else:
        penalty = param * scale**2 if scale != 1.0 else param
        if scale != 1.0:
            # param is given in the scaled units for the scale case
            penalty = param
        bkps = _linear(signal, min_size=min_size, pen=penalty)
        ref_bkps, opt = _reference_pelt(signal, penalty, min_size)
        obj = _objective(signal, bkps, penalty=penalty)

    assert bkps[-1] == n
    gaps = np.diff([0] + bkps)
    assert np.all(gaps >= min_size)
    rel_gap = max(0.0, obj - opt) / max(abs(opt), 1e-300)
    assert rel_gap <= 1e-10, (rel_gap, bkps)


@pytest.mark.parametrize("min_size", [1, 2, 5])
def test_min_size_always_respected(min_size):
    rng = np.random.default_rng(5)
    signal = _track(rng, 500, 60, 0.1, 0.01) + 4.4e6
    for kwargs in (dict(n_bkps=4), dict(pen=0.01)):
        bkps = _linear(signal, min_size=min_size, **kwargs)
        assert bkps[-1] == signal.shape[0]
        assert all(b - a >= min_size for a, b in zip([0] + bkps[:-1], bkps))
