"""Compare backward-sampling smoothers on a stochastic volatility model.

Every FFBS variant samples trajectories from the same particle approximation
of the smoothing distribution. For that discrete approximation the marginal
smoothing weights can be computed exactly (forward filtering, backward
smoothing), so the histogram of the sampled states at each time can be
compared with them. The script prints, for each smoother, the worst binned
deviation (in standard errors) over all time steps, and its CPU time.

    PYTHONPATH=. python3 examples/backward_smoothing_check.py
"""
import time

import numpy as np

import particles
from particles import state_space_models as ssm


class StochVolBounded(ssm.StochVol):
    """Stochastic volatility model with a bound on the transition density."""

    def upper_bound_log_pt(self, t):
        return -np.log(self.sigma * np.sqrt(2.0 * np.pi))


def marginal_smoothing_weights(hist):
    T = hist.T
    ws = [None] * T
    ws[-1] = hist.wgts[-1].W
    for t in reversed(range(T - 1)):
        N, Nn = hist.X[t].shape[0], hist.X[t + 1].shape[0]
        lp = hist.fk.logpt(t + 1, np.tile(hist.X[t], Nn),
                           np.repeat(hist.X[t + 1], N)).reshape(Nn, N)
        lp = lp + hist.wgts[t].lw[np.newaxis, :]
        lp -= lp.max(axis=1, keepdims=True)
        P = np.exp(lp)
        P /= P.sum(axis=1, keepdims=True)
        ws[t] = ws[t + 1] @ P
    return ws


def worst_deviation(hist, ws, paths, nbins=10):
    worst, where = 0.0, None
    for t in range(hist.T):
        x = hist.X[t]
        order = np.argsort(x)
        cp = np.cumsum(ws[t][order])
        cuts = x[order][np.minimum(np.searchsorted(cp, np.arange(1, nbins) / nbins),
                                   x.size - 1)]
        pbin = np.bincount(np.searchsorted(cuts, x, side="left"),
                           weights=ws[t], minlength=nbins)
        draws = np.asarray(paths[t])
        freq = np.bincount(np.searchsorted(cuts, draws, side="left"),
                           minlength=nbins) / draws.size
        se = np.sqrt(np.maximum(pbin * (1 - pbin), 1e-12) / draws.size)
        z = np.max(np.abs(freq - pbin) / se)
        if z > worst:
            worst, where = z, t
    return worst, where


def main():
    np.random.seed(42)
    model = StochVolBounded(sigma=0.178)
    _, data = model.simulate(30)
    N = 200
    pf = particles.SMC(fk=ssm.Bootstrap(ssm=model, data=data), N=N,
                       store_history=True)
    pf.run()
    ws = marginal_smoothing_weights(pf.hist)
    for name, meth, M in [("ON2", pf.hist.backward_sampling_ON2, 1000),
                          ("reject", pf.hist.backward_sampling_reject, 10000)]:
        np.random.seed(7)
        t0 = time.process_time()
        paths = meth(M)
        cpu = time.process_time() - t0
        z, t = worst_deviation(pf.hist, ws, paths)
        print(f"{name:7s} M={M:5d} cpu={cpu:6.3f}s  worst binned deviation "
              f"{z:5.1f} SE (t={t})")
    print("reject acceptance rate (mean over t): %.3f"
          % np.mean(pf.hist.acc_rate))


if __name__ == "__main__":
    main()
