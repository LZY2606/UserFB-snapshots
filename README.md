# libnurbs

NURBS algorithm library for modern C++. Slowly under development.

## Features

- [x] BSpline basis evaluation.
- [x] NURBS curve & surface interpolation and derivative evaluation.
- [x] Search for parameter of point on a curve or surface using the BFGS method.
- [x] Knot insertion(refinement) and removal.
- [x] Degree elevation and reduction.
- [x] Joint rational surface fitting to scattered samples with free UVs.
- [ ] NURBS curve fitting.
- [ ] ...

## Dependencies

1. [Eigen3](https://gitlab.com/libeigen/eigen) (for linear algebra)
2. [Catch2](https://github.com/catchorg/Catch2) (for unit tests)
3. [Matplot++](https://github.com/alandefreitas/matplotplusplus) (for visual tests)
4. [Google/Benchmark](https://github.com/google/benchmark) (for benchmark)

## Reference

1. [tinynurbs](https://github.com/pradeep-pyro/tinynurbs)

## Joint surface fitting

`libnurbs/Surface/SurfaceFit.hpp` provides

```cpp
SurfaceFitResult FitSurfaceSamples(const Surface& initial,
                                   const std::vector<SurfaceFitSample>& samples,
                                   const SurfaceFitOptions& options);
```

It fits a clamped rational Bezier patch (degrees 2 or 3 on the unit square,
no interior knots) to scattered points. Each `SurfaceFitSample` carries the
`target` point, an initial `uv` correspondence, a residual `weight` and an
optional `fixed_uv` flag. The result is an owning `SurfaceFitResult` with the
fitted `surface`, the final per-sample `parameters`, a `FitStatus`
(`Converged`, `IterationLimit`, `NoProgress`) and an iteration `history`.

### Local optimization

The minimizer is a damped Gauss-Newton / Levenberg-Marquardt iteration on

```
E = 0.5 * sum_j  w_j ||S(uv_j) - target_j||^2
  + 0.5 * lambda_positions * sum_i ||C_i - C0_i||^2
  + 0.5 * lambda_weights   * sum_{i>0} a_i^2
  + 0.5 * lambda_parameters* sum_j ||uv_j - uv0_j||^2
```

with `w_i = w0_i * exp(a_i)`. Every step is a full, feasible trial step; it is
accepted only when the recomputed energy decreases. Three positive
regularization weights keep the problem well posed: they are referenced to the
initial surface and initial UV, and are never reset between iterations.
Convergence is reported when the infinity norm of the projected gradient of the
full (gauge-fixed) objective reaches `gradient_tolerance`; a small step or a
small energy change alone is not enough. This is a local method: it does not
choose degrees, discover topology, or claim a global optimum.

### UV correspondence

The per-sample UVs are genuine optimization variables, updated in the same
coupled linear system as the control points and log-weights. They are not
projected onto the old surface and then frozen, so the initial correspondence
error does not propagate into the fitted geometry. The sample blocks are at
most 2x2 and are eliminated by a Schur complement, leaving only the global
block (at most `4N-1` unknowns, `N` control points) to factorize. UVs are
constrained to `[0,1]` by an active-set reduction before solving (never by
clamping an unconstrained solution); `fixed_uv` samples keep their parameters
exactly. Coincident samples share a single UV variable so duplicates cannot
drift apart.

### Weight-scale gauge

Because a rational surface is invariant under a common scaling of all weights,
only the `N-1` log-weight offsets `a_i` (`i > 0`) are free. Control point 0's
weight is kept exactly at its initial value, which fixes the gauge. A common
positive rescaling of every input weight therefore leaves the fitted geometry
and UVs unchanged, even though the individual weights scale with it. Weights
are parameterized multiplicatively and cannot cross zero.

An example is in `examples/fit_surface.cpp`.

