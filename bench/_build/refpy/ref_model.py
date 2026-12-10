#!/usr/bin/env python3
"""
Independent high-precision reference for the EPA monochloramine model used
by bench/stagnant_bench.c.  The six acid/base equilibrium species are solved
with their exact linear closed form at every RHS evaluation (the C engine
solves them with a generic Newton + finite-difference Jacobian), and the five
kinetic species are integrated with an adaptive Dormand-Prince 5(4) method at
tight tolerances.  Time unit is hours (RATE_UNITS=HR, dt/3600).

Usage: python3 ref_model.py [scenario]   (default: default300)
Writes ref_<scenario>.json next to this script.
"""
import json
import math
import sys
import os

# --- kinetic constants (same as stagnant_bench.c) ---
K1, K2, K3, K4 = 1.5e10, 7.6e-2, 1.0e6, 2.3e-3
K6, K7, K8, K9, K10 = 2.2e8, 4.0e5, 1.0e8, 3.0e7, 55.0

H0 = 2.82e-8
ALK0 = 0.004

SPECIES = ["HOCL", "NH3", "NH2CL", "NHCL2", "I"]


def equil(HOCL, NH3, H, ALK):
    """Exact solution of the six linear equilibrium residuals.

    Residual forms (driven to zero by the engine's Newton solver):
      H*OCL - 3.16e-8*HOCL = 0
      H*NH3 - 5.01e-10*NH4 = 0
      H*CO3 - 5.01e-11*HCO3 = 0
      H*HCO3 - 5.01e-7*H2CO3 = 0
      ALK - HCO3 - 2*CO3 - OH + H = 0
      H*OH - 1e-14 = 0
    """
    OH = 1.0e-14 / H
    OCL = 3.16e-8 * HOCL / H
    NH4 = H * NH3 / 5.01e-10
    b = 5.01e-11 / H          # CO3 = b*HCO3
    HCO3 = (ALK - OH + H) / (1.0 + 2.0 * b)
    CO3 = b * HCO3
    H2CO3 = H * HCO3 / 5.01e-7
    return dict(OCL=OCL, NH4=NH4, OH=OH, CO3=CO3, HCO3=HCO3, H2CO3=H2CO3)


def rhs(y):
    HOCL, NH3, NH2CL, NHCL2, I = y
    H, ALK = H0, ALK0
    e = equil(HOCL, NH3, H, ALK)
    k5 = 2.5e7 * H + 4.0e4 * e["H2CO3"] + 800.0 * e["HCO3"]
    a1 = K1 * HOCL * NH3
    a2 = K2 * NH2CL
    a3 = K3 * HOCL * NH2CL
    a4 = K4 * NHCL2
    a5 = k5 * NH2CL * NH2CL
    a6 = K6 * NHCL2 * NH3 * H
    a7 = K7 * NHCL2 * e["OH"]
    a8 = K8 * I * NHCL2
    a9 = K9 * I * NH2CL
    a10 = K10 * NH2CL * NHCL2
    return [
        -a1 + a2 - a3 + a4 + a8,
        -a1 + a2 + a5 - a6,
        a1 - a2 - a3 + a4 - a5 + a6 - a9 - a10,
        a3 - a4 + a5 - a6 - a7 - a8 - a10,
        a7 - a8 - a9,
    ]


# Dormand-Prince 5(4) coefficients
C2, C3, C4, C5, C6 = 1/5, 3/10, 4/5, 8/9, 1.0
A2 = [1/5]
A3 = [3/40, 9/40]
A4 = [44/45, -56/15, 32/9]
A5 = [19372/6561, -25360/2187, 64448/6561, -212/729]
A6 = [9017/3168, -355/33, 46732/5247, 49/176, -5103/18656]
B5 = [35/384, 0, 500/1113, 125/192, -2187/6784, 11/84]   # 5th order
B4 = [5179/57600, 0, 7571/16695, 393/640, -92097/339200, 187/2100, 1/40]  # 4th


def dopri_step(y, t, h):
    k1 = rhs(y)
    y2 = [y[i] + h * A2[0] * k1[i] for i in range(5)]
    k2 = rhs(y2)
    y3 = [y[i] + h * (A3[0] * k1[i] + A3[1] * k2[i]) for i in range(5)]
    k3 = rhs(y3)
    y4 = [y[i] + h * (A4[0] * k1[i] + A4[1] * k2[i] + A4[2] * k3[i]) for i in range(5)]
    k4 = rhs(y4)
    y5 = [y[i] + h * (A5[0] * k1[i] + A5[1] * k2[i] + A5[2] * k3[i] + A5[3] * k4[i]) for i in range(5)]
    k5 = rhs(y5)
    y6 = [y[i] + h * (A6[0] * k1[i] + A6[1] * k2[i] + A6[2] * k3[i] + A6[3] * k4[i] + A6[4] * k5[i]) for i in range(5)]
    k6 = rhs(y6)
    ynew = [y[i] + h * sum(B5[j] * kk[i] for j, kk in enumerate([k1, k2, k3, k4, k5, k6])) for i in range(5)]
    # 4th order estimate for error
    y4th = [y[i] + h * sum(B4[j] * kk[i] for j, kk in enumerate([k1, k2, k3, k4, k5, k6, k6])) for i in range(5)]
    err = [abs(ynew[i] - y4th[i]) for i in range(5)]
    return ynew, err, k6


def integrate(y0, t_end=12.0, rtol=1e-11, atol=1e-13, sample_hours=None):
    y = list(y0)
    t = 0.0
    h = 1e-7
    out = {}
    if sample_hours is None:
        sample_hours = list(range(1, int(t_end) + 1))
    boundaries = sorted(set([0.0] + [float(s) for s in sample_hours] + [float(t_end)]))
    si = 0
    next_sample = float(sample_hours[0]) if sample_hours else t_end
    nsteps = 0
    while t < t_end - 1e-15:
        # never step past the next reporting boundary or the end
        h = min(h, t_end - t, next_sample - t if t < next_sample else t_end - t)
        if h <= 0.0:
            if abs(t - next_sample) < 1e-12:
                out[int(round(next_sample))] = list(y)
                si += 1
                if si < len(sample_hours):
                    next_sample = float(sample_hours[si])
                else:
                    next_sample = t_end
            else:
                h = min(1e-12, t_end - t)
            continue
        ynew, err, _ = dopri_step(y, t, h)
        scale = [atol + rtol * abs(y[i]) for i in range(5)]
        e = max(err[i] / scale[i] for i in range(5))
        nsteps += 1
        if e <= 1.0:
            t += h
            y = ynew
            if abs(t - next_sample) <= 1e-9 * max(1.0, next_sample):
                t = next_sample
                out[int(round(next_sample))] = list(y)
                si += 1
                if si < len(sample_hours):
                    next_sample = float(sample_hours[si])
                else:
                    next_sample = t_end
            if e == 0.0:
                fac = 5.0
            else:
                fac = min(5.0, max(0.2, 0.9 * e ** -0.2))
            h *= fac
        else:
            h *= max(0.1, 0.9 * e ** -0.2)
        if h < 1e-18:
            raise RuntimeError("step too small at t=%g" % t)
    while si < len(sample_hours):
        out[sample_hours[si]] = list(y); si += 1
    return out, nsteps


SCENARIOS = {
    "default300": {
        "objects": {
            "M1": {"HOCL": 2.5e-5, "NH3": 1.2e-5, "NH2CL": 4.0e-5, "NHCL2": 0.0, "I": 0.0},
            "M2": {"HOCL": 5.0e-5, "NH3": 8.0e-6, "NH2CL": 4.0e-5, "NHCL2": 0.0, "I": 0.0},
            "M3": {"HOCL": 1.5e-5, "NH3": 2.5e-5, "NH2CL": 4.0e-5, "NHCL2": 0.0, "I": 0.0},
            "T1": {"HOCL": 3.5e-5, "NH3": 1.0e-5, "NH2CL": 4.0e-5, "NHCL2": 0.0, "I": 0.0},
        },
        "hours": 12,
    },
}


def main():
    scen = sys.argv[1] if len(sys.argv) > 1 else "default300"
    cfg = SCENARIOS[scen]
    result = {"scenario": scen, "hours": cfg["hours"], "objects": {}}
    total_steps = 0
    for obj, init in cfg["objects"].items():
        y0 = [init[s] for s in SPECIES]
        samples, nsteps = integrate(y0, t_end=float(cfg["hours"]))
        total_steps += nsteps
        result["objects"][obj] = {
            str(h): {s: samples[h][i] for i, s in enumerate(SPECIES)}
            for h in sorted(samples)
        }
        print("%s %s steps=%d" % (scen, obj, nsteps))
        for h in sorted(samples):
            print("  h=%2d " % h + "  ".join("%s=%.10e" % (s, samples[h][i])
                                             for i, s in enumerate(SPECIES)))
    outpath = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "ref_%s.json" % scen)
    with open(outpath, "w") as f:
        json.dump(result, f, indent=1)
    print("wrote", outpath, "total_steps", total_steps)


if __name__ == "__main__":
    main()
