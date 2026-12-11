"""Score a synthetic batch of station ensemble forecasts.

Prints the mean CRPS per estimator for a batch of temperature forecasts
(reported to 0.1 degree, a few members missing per station), once in degC and
once in K, and the traced peak memory of the ensemble scores for growing
ensemble sizes.
"""

import time
import tracemalloc

import numpy as np

import scoringrules as sr


def station_batch(rng, n_stations=40, n_members=51, n_missing=3):
    clim = rng.normal(12.0, 6.0, size=(n_stations, 1))
    obs = np.round(clim[:, 0] + rng.normal(0.0, 1.5, size=n_stations), 1)
    fct = np.round(clim + rng.normal(0.0, 1.5, size=(n_stations, n_members)), 1)
    for k in range(n_stations):
        if k % 2 == 0:
            fct[k, rng.choice(n_members, n_missing, replace=False)] = np.nan
    return obs, fct


def traced(fn):
    tracemalloc.start()
    t0 = time.process_time()
    fn()
    cpu = time.process_time() - t0
    peak = tracemalloc.get_traced_memory()[1]
    tracemalloc.stop()
    return peak / 2**20, cpu


def main():
    rng = np.random.default_rng(20261211)
    obs, fct = station_batch(rng)
    print("mean CRPS over the station batch (missing members omitted)")
    print(f"{'estimator':>10} {'degC':>12} {'K':>12}")
    for est in ["nrg", "qd", "fair", "pwm"]:
        c = sr.crps_ensemble(obs, fct, estimator=est, nan_policy="omit")
        k = sr.crps_ensemble(
            obs + 273.15, fct + 273.15, estimator=est, nan_policy="omit"
        )
        print(f"{est:>10} {np.mean(c):12.6f} {np.mean(k):12.6f}")

    print()
    print("traced peak memory (MiB) / CPU seconds, 4 stations")
    head = ["crps fair", "energy fair", "variogram fair"]
    print(f"{'members':>8} " + " ".join(f"{h:>18}" for h in head))
    for m in [250, 500, 1000, 2000]:
        o = rng.normal(size=4)
        x = rng.normal(size=(4, m))
        om = rng.normal(size=(4, 8))
        xm = rng.normal(size=(4, m // 4, 8))
        ov = rng.normal(size=(4, 10))
        xv = rng.normal(size=(4, m // 16, 10))
        a = traced(lambda: sr.crps_ensemble(o, x, estimator="fair"))
        b = traced(lambda: sr.es_ensemble(om, xm, estimator="fair"))
        c = traced(lambda: sr.vs_ensemble(ov, xv, estimator="fair"))
        print(
            f"{m:>8} "
            + " ".join(f"{p:9.1f} /{t:6.3f}s" for p, t in (a, b, c))
        )


if __name__ == "__main__":
    main()
