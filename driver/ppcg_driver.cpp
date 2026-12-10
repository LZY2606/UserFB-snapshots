#include "chunk.h"
#include "comms.h"
#include "drivers.h"
#include "kernel_interface.h"
#include <cfloat>
#include <cmath>

void ppcg_inner_iterations(Chunk *chunks, Settings &settings, int inner_steps);
void ppcg_eigenvalues_init(Chunk *chunks, Settings &settings);
int ppcg_inner_steps_estimate(const Chunk *chunk, int max_iters);

// Performs a full solve with the PPCG solver
void ppcg_driver(Chunk *chunks, Settings &settings, double rx, double ry, double *error) {
  int tt;
  double rro = 0.0;
  int num_ppcg_iters = 0;
  int num_cg_iters = 0;
  int inner_steps = settings.ppcg_inner_steps;

  // Perform CG initialisation
  cg_init_driver(chunks, settings, rx, ry, &rro);

  // Iterate till convergence
  for (tt = 0; tt < settings.max_iters; ++tt) {
    // If we have already ran PPCG inner iterations, continue
    // If we are error switching, check the error
    // If not error switching, perform preset iterations
    // Perform enough iterations to converge eigenvalues
    bool is_switch_to_ppcg = (num_ppcg_iters) || (settings.error_switch ? (*error < settings.eps_lim) && (tt > CG_ITERS_FOR_EIGENVALUES)
                                                                        : (tt >= settings.presteps));

    if (!is_switch_to_ppcg) {
      // Perform a CG iteration
      cg_main_step_driver(chunks, settings, tt, &rro, error);
      num_cg_iters++;
    } else {
      num_ppcg_iters++;

      // If first step perform initialisation
      if (num_ppcg_iters == 1) {
        // Initialise the eigenvalues and Chebyshev coefficients
        ppcg_eigenvalues_init(chunks, settings);

        if (inner_steps == -1) {
          inner_steps = ppcg_inner_steps_estimate(&(chunks[0]), settings.max_iters);
        }

        cheby_coef_driver(chunks, settings, inner_steps);

        ppcg_init_driver(chunks, settings, &rro);
      }

      ppcg_main_step_driver(chunks, settings, &rro, error, inner_steps);
    }

    halo_update_driver(chunks, settings, 1);

    // Use the same convergence measure as the CG solver, so that both solvers
    // stop at a comparable residual level rather than squaring it.
    if (sqrt(fabs(*error)) < settings.eps) break;
  }

  // The inner iterations leave the sd halos current but u stale; synchronise u
  // before the solve is finalised, otherwise the residual and energy written
  // out are computed against a partly stale field.
  reset_fields_to_exchange(settings);
  settings.fields_to_exchange[FIELD_U] = true;
  halo_update_driver(chunks, settings, 1);

  print_and_log(settings, " CG: \t\t\t%d iterations\n", num_cg_iters);
  print_and_log(settings, " PPCG: \t\t\t%d iterations (%d inner iterations per)\n", num_ppcg_iters, inner_steps);
}

// Initialises the spectral bounds used by the Chebyshev inner iterations.
// The operator is A = I + L, with L the weighted graph Laplacian built from the
// face conductivities kx and ky.  Rigorous lower and upper bounds for the
// spectrum are derived from the matrix rows, so no CG eigenvalue estimates (and
// hence no lengthy CG pre-iterations) are required.
void ppcg_eigenvalues_init(Chunk *chunks, Settings &settings) {
  for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
    chunks[cc].eigmin = DBL_MAX;
    chunks[cc].eigmax = -DBL_MAX;

    if (settings.kernel_language == Kernel_Language::C) {
      run_ppcg_eig_bounds(&(chunks[cc]), settings, &(chunks[cc].eigmin), &(chunks[cc].eigmax));
    } else if (settings.kernel_language == Kernel_Language::FORTRAN) {
    }
  }

  // Rows on different ranks contribute to the same global bounds
  double eigmin = DBL_MAX;
  double eigmax = -DBL_MAX;
  for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
    eigmin = tealeaf_MIN(eigmin, chunks[cc].eigmin);
    eigmax = tealeaf_MAX(eigmax, chunks[cc].eigmax);
  }
  min_over_ranks(settings, &eigmin);
  max_over_ranks(settings, &eigmax);

  for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
    chunks[cc].eigmin = eigmin;
    chunks[cc].eigmax = eigmax;
  }

  if (eigmin < 0.0 || eigmax < 0.0 || eigmin > eigmax) {
    die(__LINE__, __FILE__, "Calculated invalid eigenvalue bounds.\n");
  }

  print_and_log(settings, "Min. eigenvalue: \t%.12e\nMax. eigenvalue: \t%.12e\n", eigmin, eigmax);
}

// Picks the number of Chebyshev inner iterations per PPCG step.
// Each inner step is one Chebyshev polynomial application, while every outer
// step costs an additional matvec and a pair of global reductions.  PPCG
// balances the two by keeping the inner iteration count on the order of
// sqrt(condition number): fewer inner steps make the outer CG iteration stagnate,
// more of them only re-solve the inner system that the next outer step will
// update anyway.  The constant below was chosen so that the iteration count is
// sensible for both well and ill conditioned problems.
int ppcg_inner_steps_estimate(const Chunk *chunk, int max_iters) {
  const double cond = chunk->eigmax / chunk->eigmin;
  if (!(cond >= 1.0)) return 1;

  int steps = static_cast<int>(std::ceil(3.0 * std::sqrt(cond)));
  if (steps < 1) steps = 1;

  // The Chebyshev coefficient arrays hold max_iters entries
  if (steps > max_iters) steps = max_iters;

  return steps;
}

// Invokes the PPCG initialisation kernels
void ppcg_init_driver(Chunk *chunks, Settings &settings, double *rro) {
  for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
    if (settings.kernel_language == Kernel_Language::C) {
      run_calculate_residual(&(chunks[cc]), settings);
    } else if (settings.kernel_language == Kernel_Language::FORTRAN) {
    }
  }

  reset_fields_to_exchange(settings);
  settings.fields_to_exchange[FIELD_P] = true;
  halo_update_driver(chunks, settings, 1);

  sum_over_ranks(settings, rro);
}

// Invokes the main PPCG solver kernels
void ppcg_main_step_driver(Chunk *chunks, Settings &settings, double *rro, double *error, int inner_steps) {
  double pw = 0.0;

  for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
    if (settings.kernel_language == Kernel_Language::C) {
      run_cg_calc_w(&(chunks[cc]), settings, &pw);
    } else if (settings.kernel_language == Kernel_Language::FORTRAN) {
    }
  }

  sum_over_ranks(settings, &pw);

  double alpha = *rro / pw;
  double rrn = 0.0;

  for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
    if (settings.kernel_language == Kernel_Language::C) {
      run_cg_calc_ur(&(chunks[cc]), settings, alpha, &rrn);
    } else if (settings.kernel_language == Kernel_Language::FORTRAN) {
    }
  }

  // Perform the inner iterations
  ppcg_inner_iterations(chunks, settings, inner_steps);

  rrn = 0.0;
  for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
    if (settings.kernel_language == Kernel_Language::C) {
      run_calculate_2norm(&(chunks[cc]), settings, chunks[cc].r, &rrn);
    }
  }

  sum_over_ranks(settings, &rrn);

  double beta = rrn / *rro;

  for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
    if (settings.kernel_language == Kernel_Language::C) {
      run_cg_calc_p(&(chunks[cc]), settings, beta);
    } else if (settings.kernel_language == Kernel_Language::FORTRAN) {
    }
  }

  *error = rrn;
  *rro = rrn;
}

// Performs the inner iterations of the PPCG solver
void ppcg_inner_iterations(Chunk *chunks, Settings &settings, int inner_steps) {
  for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
    if (settings.kernel_language == Kernel_Language::C) {
      run_ppcg_init(&(chunks[cc]), settings);
    } else if (settings.kernel_language == Kernel_Language::FORTRAN) {
    }
  }

  reset_fields_to_exchange(settings);
  settings.fields_to_exchange[FIELD_SD] = true;

  for (int pp = 0; pp < inner_steps; ++pp) {
    halo_update_driver(chunks, settings, 1);

    for (int cc = 0; cc < settings.num_chunks_per_rank; ++cc) {
      if (settings.kernel_language == Kernel_Language::C) {
        run_ppcg_inner_iteration(&(chunks[cc]), settings, chunks[cc].cheby_alphas[pp], chunks[cc].cheby_betas[pp]);
      } else if (settings.kernel_language == Kernel_Language::FORTRAN) {
      }
    }
  }

  reset_fields_to_exchange(settings);
  settings.fields_to_exchange[FIELD_P] = true;
}
