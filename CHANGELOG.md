# Changelog

## Unreleased

* Automatic smoothing is now invariant to a uniform scaling of the data sites
  and of the weights. The automatic parameter keeps its definition
  `1 / (1 + tr(R) / (6 tr(QtwQ)))`, but the solver now carries the unrounded
  ratio `(1 - p) / p`, so data given in small units (metres, picometres) no
  longer degenerates into an interpolant when `p` rounds to `1` in `f64`.
* Data sites are validated by comparing values directly instead of using a
  relative "almost equal" test. Strictly increasing absolute coordinates
  (Unix timestamps, absolute depths) are accepted again.
* The univariate system is assembled directly as a symmetric positive-definite
  five-diagonal matrix and solved with a dedicated band LDL^T factorization,
  reusing one factorization for all channels. Grid smoothing is substantially
  faster (about 5x for a 500x500 grid) with unchanged coefficients.
* Spline evaluation no longer uses a relative "almost equal" bin test, which
  could misplace values of absolute coordinates on the first interval.

## v0.5.0 (01.05.2026)

* Fix 3D spline evaluation layout handling for multivariate data.
* Update dependencies for `ndarray` 0.17 and replace deprecated reshape calls with explicit layout-aware reshaping.


## v0.4.0 (20.04.2022)
* Update to ndarray 0.15 and sprs 0.11


## v0.3.0 (22.03.2020)

* Add `Real` pub trait. Trait `Real` is only implemented for `f32` and `f64`, 
  including the traits needed for computing smoothing splines, manipulating n-d arrays and 
  sparse matrices and also checking almost equality.
* Use `thiserror` crate for errors management
* Refactoring


## v0.2.1 (21.03.2020)

* Refactoring
* Fix typos in doc


## v0.2.0 (20.03.2020)

* API changes: rename smoothing parameter setters: `with_smoothing` -> `with_smooth`
* Slight fix docs


## v0.1.0 (20.03.2020)

* Initial public release
