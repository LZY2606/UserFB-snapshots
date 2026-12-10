#!/usr/bin/env python3
"""Compare bench_full-style tables.

Usage: analyze.py <candidate.txt> <reference.txt> [rtol] [atol]
Tables: first token = hour, then one value per (object x species) in the
fixed order M1,M2,M3,T1 x NH2CL,NHCL2,HOCL,NH3,I (20 values).  The older
10-column bench output is also accepted (10 values: M1..M3 x
NH2CL,NHCL2,HOCL + T1 NH2CL).

Prints the max over report times/values of |cand-ref| / (rtol*|ref|+atol),
which is the ratio of the deviation to the solver tolerance band.
"""
import sys

def load(path):
    rows = []
    with open(path) as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            try:
                hour = int(p[0])
                vals = [float(x) for x in p[1:]]
            except ValueError:
                continue  # header
            rows.append((hour, vals))
    return rows

def main():
    cand = load(sys.argv[1])
    ref = load(sys.argv[2])
    rtol = float(sys.argv[3]) if len(sys.argv) > 3 else 1e-4
    atol = float(sys.argv[4]) if len(sys.argv) > 4 else 1e-8
    names20 = [f"{o}:{s}" for o in ("M1","M2","M3","T1")
               for s in ("NH2CL","NHCL2","HOCL","NH3","I")]
    names10 = [f"{o}:{s}" for o in ("M1","M2","M3")
               for s in ("NH2CL","NHCL2","HOCL")] + ["T1:NH2CL"]
    ncol = len(cand[0][1]) if cand else 0
    if ncol == 20:
        names = names20
    elif ncol == 10:
        names = names10
    else:
        nobj = ncol // 5
        specs = ("NH2CL", "NHCL2", "HOCL", "NH3", "I")
        names = [f"O{o+1}:{specs[s]}" for o in range(nobj) for s in range(5)]
        if len(names) != ncol:
            names = [f"c{i}" for i in range(ncol)]
    maxratio = 0.0
    worst = None
    pervar = {}
    for (hc, vc), (hr, vr) in zip(cand, ref):
        if hc != hr:
            print(f"hour mismatch cand {hc} ref {hr}")
        for i, (c, r) in enumerate(zip(vc, vr)):
            band = rtol*abs(r) + atol
            ratio = abs(c-r)/band if band > 0 else float('inf')
            if ratio > pervar.get(names[i], (0,))[0]:
                pervar[names[i]] = (ratio, hc, c, r, abs(c-r))
            if ratio > maxratio:
                maxratio = ratio
                worst = (hc, names[i], c, r, abs(c-r), band)
    print(f"columns={ncol} hours={len(cand)} max_ratio_vs_band={maxratio:.4f} (limit 2.5)")
    if worst:
        h, n, c, r, d, b = worst
        print(f"  worst: hour={h} {n} cand={c:.6e} ref={r:.6e} diff={d:.3e} band={b:.3e}")
    print("  per-variable max ratio:")
    for n in names:
        if n in pervar:
            ratio, h, c, r, d = pervar[n]
            print(f"    {n:10s} ratio={ratio:7.3f} h={h:2d} diff={d:.3e} ref={r:.6e}")

if __name__ == "__main__":
    main()
