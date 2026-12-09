"""Station position traces: the same track expressed in a local frame and in
projected (UTM-like) coordinates should segment identically."""
import sys
import time
import warnings

import numpy as np

sys.path.insert(0, "src")
warnings.simplefilter("ignore")
import ruptures as rpt  # noqa: E402


def track(rng, n, seglen, step, sd):
    x = np.empty(n)
    lvl, a = 0.0, 0
    while a < n:
        L = int(rng.integers(seglen // 2, seglen * 3 // 2))
        x[a : a + L] = lvl
        lvl += step * rng.choice([-1.0, 1.0]) * rng.uniform(0.6, 1.4)
        a += L
    return x + sd * rng.standard_normal(n)


rng = np.random.default_rng(7)
sd = 0.004  # metres
local = track(rng, 2000, 100, 0.03, sd)
pen = 2 * 3 * np.log(local.size) * sd**2 * 4

print("same track, penalised (pen=%.3g), linear kernel" % pen)
ref = rpt.KernelCPD(kernel="linear", min_size=3).fit(local).predict(pen=pen)
print("  local frame           : %3d change points" % (len(ref) - 1))
for off in (1.0e5, 1.0e6, 4.4e6):
    b = rpt.KernelCPD(kernel="linear", min_size=3).fit(local + off).predict(pen=pen)
    print("  + %-9.3g          : %3d change points, same as local: %s" % (off, len(b) - 1, b == ref))

k = len(ref) - 1
b = rpt.KernelCPD(kernel="linear", min_size=3).fit(local + 4.4e6).predict(n_bkps=k)
print("same track, n_bkps=%d: UTM result same as local: %s" % (k, b == rpt.KernelCPD(kernel="linear", min_size=3).fit(local).predict(n_bkps=k)))

long = track(rng, 30000, 1800, 2.0, 1.0)
t0 = time.process_time()
b = rpt.KernelCPD(kernel="linear", min_size=3).fit(long).predict(pen=2 * 3 * np.log(long.size) * 4)
print("30000-sample trace, penalised: %d change points, %.3f s CPU" % (len(b) - 1, time.process_time() - t0))
