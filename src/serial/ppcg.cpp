#include "chunk.h"
#include "shared.h"
#include <cfloat>

/*
 *		PPCG SOLVER KERNEL
 */

// Bounds the spectrum of the linear operator using Gershgorin row circles.
// The operator is A = I + L, with L a weighted graph Laplacian whose
// off-diagonal weights are the face conductivities kx/ky.  Every row therefore
// gives a lower bound of exactly one and an upper bound of one plus twice the
// sum of its off-diagonal entries.  These bounds are rigorous, so the
// Chebyshev coefficients they produce are valid without a Lanczos estimate.
void ppcg_eig_bounds(const int x, const int y, const int halo_depth, double *eigmin, double *eigmax, const double *kx, const double *ky) {
  double local_max = -DBL_MAX;

  for (int jj = halo_depth; jj < y - halo_depth; ++jj) {
    for (int kk = halo_depth; kk < x - halo_depth; ++kk) {
      const int index = kk + jj * x;
      const double row = kx[index + 1] + kx[index] + ky[index + x] + ky[index];
      local_max = tealeaf_MAX(local_max, 1.0 + 2.0 * row);
    }
  }

  *eigmin = tealeaf_MIN(*eigmin, 1.0);
  *eigmax = tealeaf_MAX(*eigmax, local_max);
}

// Initialises the PPCG solver
void ppcg_init(const int x, const int y, const int halo_depth, double theta, const double *r, double *sd) {
  for (int jj = halo_depth; jj < y - halo_depth; ++jj) {
    for (int kk = halo_depth; kk < x - halo_depth; ++kk) {
      const int index = kk + jj * x;
      sd[index] = r[index] / theta;
    }
  }
}

// The PPCG inner iteration
void ppcg_inner_iteration(const int x, const int y, const int halo_depth, double alpha, double beta, double *u, double *r, const double *kx,
                          const double *ky, double *sd) {
  for (int jj = halo_depth; jj < y - halo_depth; ++jj) {
    for (int kk = halo_depth; kk < x - halo_depth; ++kk) {
      const int index = kk + jj * x;
      const double smvp = tealeaf_SMVP(sd);
      r[index] -= smvp;
      u[index] += sd[index];
    }
  }

  for (int jj = halo_depth; jj < y - halo_depth; ++jj) {
    for (int kk = halo_depth; kk < x - halo_depth; ++kk) {
      const int index = kk + jj * x;
      sd[index] = alpha * sd[index] + beta * r[index];
    }
  }
}

// PPCG solver kernels
void run_ppcg_eig_bounds(Chunk *chunk, Settings &settings, double *eigmin, double *eigmax) {
  START_PROFILING(settings.kernel_profile);
  ppcg_eig_bounds(chunk->x, chunk->y, settings.halo_depth, eigmin, eigmax, chunk->kx, chunk->ky);
  STOP_PROFILING(settings.kernel_profile, __func__);
}

void run_ppcg_init(Chunk *chunk, Settings &settings) {
  START_PROFILING(settings.kernel_profile);
  ppcg_init(chunk->x, chunk->y, settings.halo_depth, chunk->theta, chunk->r, chunk->sd);
  STOP_PROFILING(settings.kernel_profile, __func__);
}

void run_ppcg_inner_iteration(Chunk *chunk, Settings &settings, double alpha, double beta) {
  START_PROFILING(settings.kernel_profile);
  ppcg_inner_iteration(chunk->x, chunk->y, settings.halo_depth, alpha, beta, chunk->u, chunk->r, chunk->kx, chunk->ky, chunk->sd);
  STOP_PROFILING(settings.kernel_profile, __func__);
}
