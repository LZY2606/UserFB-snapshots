#ifndef EKCPD_LINEAR_H
#define EKCPD_LINEAR_H

/*
 * Numerically stable, translation- and scale-robust implementations of the
 * linear-kernel (== L2 within-segment centered sum of squares) change-point
 * dynamic programs used by ruptures.KernelCPD(kernel="linear").
 *
 * The segment cost is
 *     C(s, t) = sum_d ( sum_{i=s}^{t-1} x[i,d]^2
 *                       - (sum_{i=s}^{t-1} x[i,d])^2 / (t - s) ),
 * but it is evaluated with Welford's online centered-statistics recurrence
 * while scanning candidate starts backwards, so that large absolute
 * coordinates (e.g. projected coordinates of several million metres with
 * millimetre noise) or arbitrary between-site level jumps cannot cause
 * catastrophic cancellation.
 *
 * Path-matrix layouts are identical to the generic kernel implementation so
 * that the Cython wrappers and the Python reconstruction stay unchanged:
 *   ekcpd_linear_compute:       M_path[(t)*(n_bkps+1) + k] = predecessor s
 *   ekcpd_linear_pelt_compute:  M_path[t]                  = predecessor s
 */

void ekcpd_linear_compute(double *signal, int n_samples, int n_dims,
                          int n_bkps, int min_size, int *M_path);

void ekcpd_linear_pelt_compute(double *signal, int n_samples, int n_dims,
                               double beta, int min_size, int *M_path);

#endif /* EKCPD_LINEAR_H */
