# Changelog

## Unreleased

- Fix systematic over-estimation of the infinitesimal-jackknife variance for
  forests with few trees: the bias correction now applies the finite-tree
  B/(B-1) degrees-of-freedom adjustment to the Monte-Carlo noise term and
  the matching denominator-B covariance attenuation rescale. Averages over
  repeated/sliced small forests (8-120 trees) now agree with the
  many-tree reference within the same tolerances as the large-forest result,
  while estimates from thousands of trees change by well under 2%.
- Make memory-constrained computation stream in-bag count columns and test
  chunks with bounded temporary buffers instead of allocating the full
  ``(n_train, n_trees)`` ``inbag - 1`` matrix and square reduction. Peak
  traced memory is now essentially independent of training-set size and
  tree count (about 2-3 MiB at 40,000 rows and 120 trees with a 1 MB limit,
  calibration enabled), and calibration reuses a non-copying column subset
  in constrained mode. Public signatures and return shapes are unchanged.

## 0.9 (2026-10-03)

- Add opt-in class-probability IJ variance via `class_index`, preserving binary
  vote-fraction behavior and warning on legacy multiclass hard-label variance.
  Add Wine multiclass examples and per-class calibration/error diagnostics.

- Remove duecredit integration and preserve scientific citations in docstrings.
- Remove unused coverage configuration and the obsolete root GitHub Pages marker.

- Add optional progress reporting for memory-constrained variance
  calculations.

- Improvement of calibration method, with proper documentation and
  six benchmarks.

- fix `inbag[0:n_trees]` improperly trimming the matrix in the case 
  n_train > n_trees, for the calculation of the bias correction

## 0.8 (2026-07-25)

The main feature of this release is compatibility with scikit-learn 1.9.

- Support the `sample_weight` signature used by scikit-learn 1.9 forest
  internals.
- Test against the latest bugfix release of every scikit-learn minor series
  from 1.0 through 1.9, plus the latest release below 2.0.
- Support Python 3.12 and pytest 9.
- Adopt a modern `pyproject.toml` build and `src/` package layout.
- Publish reproducible documentation through GitHub Pages without relying on
  external example datasets.
