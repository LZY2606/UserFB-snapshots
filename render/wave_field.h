#ifndef PINGO_WAVE_FIELD_H
#define PINGO_WAVE_FIELD_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Continuous three-dimensional ripple field.
 *
 * The field is a finite sum of atomic Gaussian-enveloped plane waves:
 *
 *   f(x) = SUM_i a_i * exp(-0.5 * (x-mu_i)^T C_i^-1 (x-mu_i))
 *                        * cos(k_i . (x-mu_i) + phi_i)
 *
 * Each atom owns a local center mu, a symmetric positive definite 3x3
 * covariance C (radians/local-length frequency vector k), a signed amplitude
 * a and a phase phi. The field is built once, copied into private storage and
 * is read-only afterwards: several materials and renderers may share one
 * field, and queries never write into it. The caller releases it explicitly
 * with wave_field_destroy().
 */
typedef struct WaveAtom {
  double mu[3];    /* local center */
  double C[3][3];  /* symmetric positive definite covariance */
  double k[3];     /* frequency vector, radians per local length unit */
  double a;        /* signed amplitude */
  double phi;      /* phase, radians */
} WaveAtom;

typedef struct WaveField WaveField;

enum WaveFieldStatus {
  WAVE_OK = 0,
  WAVE_NULL_ARGUMENT = 1,
  WAVE_INVALID_ATOM = 2,
  WAVE_INVALID_FOOTPRINT = 3,
  WAVE_OVERFLOW = 4
};

/**
 * Creates a field from `count` atoms, copying every value (including C).
 * The caller may modify or release `atoms` after this call. Every atom must
 * be finite and its C must be symmetric positive definite. Returns NULL on
 * invalid input or allocation failure.
 */
WaveField *wave_field_create(const WaveAtom *atoms, size_t count);

/** Releases a field created by wave_field_create(). */
void wave_field_destroy(WaveField *field);

/** Number of atoms held by the field. */
size_t wave_field_count(const WaveField *field);

/**
 * Result of one filtered sample.
 *
 * F and G are the analytic Gaussian convolutions
 *   F = E[f(P + xi)],  G = E[grad f(P + xi)] = grad_P F
 * with xi ~ N(0, Sigma) and Sigma fixed for the query.
 *
 * ErrorValue and ErrorGradient are conservative upper bounds on the error
 * caused by atoms the spatial hierarchy skipped:
 *   |F - Fexact| <= ErrorValue
 *   ||G - Gexact||_2 <= ErrorGradient
 * where Fexact/Gexact is the complete leaf-by-leaf analytic sum. They cover
 * every unevaluated atom and never use signed cancellation. With both
 * tolerances zero the complete sum is evaluated and both bounds are zero.
 *
 * NodeVisits counts hierarchy nodes entered; LeafEvaluations counts atom
 * analytic value/gradient evaluations performed (each evaluated atom once).
 */
typedef struct WaveSample {
  double F;
  double G[3];
  double ErrorValue;
  double ErrorGradient;
  size_t NodeVisits;
  size_t LeafEvaluations;
} WaveSample;

/**
 * Samples the field at P with footprint covariance Sigma (row-major 3x3,
 * symmetric positive semidefinite; zero and rank-1/rank-2 matrices are
 * supported directly - no diagonal jitter is added). tol_value and
 * tol_gradient are non-negative absolute tolerances for the skipped-term
 * bounds. On failure the destination `*out` is left unchanged.
 */
int wave_field_sample(const WaveField *field, const double P[3],
                      const double Sigma[3][3], double tol_value,
                      double tol_gradient, WaveSample *out);

#ifdef __cplusplus
}
#endif

#endif /* PINGO_WAVE_FIELD_H */
