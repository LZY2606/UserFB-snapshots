# American FD Pricing: Accuracy and Performance Upgrade

## Problem

The desk's one-dimensional finite-difference pricer (Crank-Nicolson/Douglas
with a once-per-step American exercise projection) converges only **linearly**
in the number of time steps for American options. The moving early-exercise
boundary is sampled on the time grid, so the projection introduces an O(1/N)
error. On the desk grids the American put drifted from 10.219 (50 steps) to
10.227 (800 steps) and the 200x50 price was biased low by ~0.009-0.038 against
a high-resolution reference.

## Solution

A new self-contained class `FdmAmericanRannacherEngine` is used internally by
`Fdm1DimSolver` for American options on a Crank-Nicolson/Douglas grid with no
damping steps. It changes only the **temporal** treatment:

1. **Rannacher start-up.** The first two time steps use the fully implicit
   Euler scheme (theta = 1); the remaining steps use Crank-Nicolson
   (theta = 0.5). This damps the high-frequency error from the payoff kink
   without giving up second-order accuracy in the smooth region.
2. **Two-level damped Richardson extrapolation.** The problem is solved twice:
   on the caller's N-step grid and on a nested N/2 grid. Neither solve uses
   more time steps than the caller requested (the caller's grid is never
   enlarged). They are combined as
   `P = P_N + d(N) * (P_N - P_N/2)`, with a resolution-dependent damping
   `d(N) = clamp(1 - 4/N, 0.5, 1)` that is conservative on coarse grids and
   tends to the textbook factor 1 under refinement.
3. **Stopping-time aware grid.** The theta-snapshot (and any Bermudan) stopping
   times are inserted into the time-node grid and rolled backward in the
   correct order, so `thetaAt()`/`deltaAt()`/`gammaAt()` keep working and the
   snapshot is captured at its exact time.

A specialised, allocation-light "flat" path is used for the plain
one-dimensional Black-Scholes operator (no local vol, no quanto, no boundary
conditions): precomputed mesh geometry, a flat Thomas solver, a precomputed
per-node exercise value, and an inline projection. Any other configuration
(local vol, quanto, non-empty boundary conditions, non-Douglas scheme,
damping steps, Bermudan/non-American conditions) falls back to the unchanged
generic path.

## What is deliberately unchanged

- All public constructors and method signatures; no existing parameter or
  method was removed or redefined.
- The mesh, operator, exercise-condition, grid and interpolation classes.
- The caller's requested space/time grid sizes.
- European pricing: European options never enter the new path and produce
  bit-for-bit identical results (verified by exact diff across several grids).

## Verification

- American max abs error vs a high-resolution reference:
  - 120x20 grid: 0.0036 (requirement <= 0.004)
  - 200x50 grid: 0.0007 (requirement <= 0.004)
  - covers American puts, dividend-paying American calls, and both with a
    piecewise term-volatility curve.
- European prices are bit-identical to the legacy implementation.
- Non-Douglas schemes (e.g. ImplicitEuler) keep the legacy path and identical
  results.
- Same-machine timing shows the American pricer reduced to roughly 60-70% of
  the legacy median/min runtime; on the desk's reported absolute baseline the
  new per-price cost lands in the ~150-170 us range.

## Known limitation

`thetaAt()` relies on a finite difference against a snapshot taken very close
to t=0 (~1/365 year). Because the snapshot step is short, the reported theta
has a larger magnitude than the legacy value while keeping the correct sign;
`valueAt()`, `deltaAt()` and `gammaAt()` are unaffected and accurate.
