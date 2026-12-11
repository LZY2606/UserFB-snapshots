/*################################################################################
  ##
  ##   Copyright (C) 2011-2023 Keith O'Hara
  ##
  ##   This file is part of the MCMC C++ library.
  ##
  ##   Licensed under the Apache License, Version 2.0 (the "License");
  ##   you may not use this file except in compliance with the License.
  ##   You may obtain a copy of the License at
  ##
  ##       http://www.apache.org/licenses/LICENSE-2.0
  ##
  ##   Unless required by applicable law or agreed to in writing, software
  ##   distributed under the License is distributed on an "AS IS" BASIS,
  ##   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
  ##   See the License for the specific language governing permissions and
  ##   limitations under the License.
  ##
  ################################################################################*/
 
/*
 * Metropolis-adjusted Langevin algorithm (MALA)
 */

#include "mcmc.hpp" 

// [MCMC_BEGIN]
mcmclib_inline
bool
mcmc::internal::mala_impl(
    const ColVec_t& initial_vals, 
    std::function<fp_t (const ColVec_t& vals_inp, ColVec_t* grad_out, void* target_data)> target_log_kernel, 
    Mat_t& draws_out, 
    void* target_data, 
    algo_settings_t* settings_inp
)
{
    bool success = false;

    const size_t n_vals = BMO_MATOPS_SIZE(initial_vals);

    //
    // MALA settings

    algo_settings_t settings;

    if (settings_inp) {
        settings = *settings_inp;
    }

    const size_t n_burnin_draws = settings.mala_settings.n_burnin_draws;
    const size_t n_keep_draws   = settings.mala_settings.n_keep_draws;
    const size_t n_total_draws  = n_burnin_draws + n_keep_draws;

    const fp_t step_size = settings.mala_settings.step_size;
    const fp_t step_size_sq = step_size * step_size;

    const Mat_t precond_matrix = (BMO_MATOPS_SIZE(settings.mala_settings.precond_mat) == n_vals*n_vals) ? settings.mala_settings.precond_mat : BMO_MATOPS_EYE(n_vals);
    const Mat_t sqrt_precond_matrix = BMO_MATOPS_CHOL_LOWER(precond_matrix);
    const Mat_t prop_cov_matrix = step_size_sq * precond_matrix;

    const bool vals_bound = settings.vals_bound;
    
    const ColVec_t lower_bounds = settings.lower_bounds;
    const ColVec_t upper_bounds = settings.upper_bounds;

    const ColVecInt_t bounds_type = determine_bounds_type(vals_bound, n_vals, lower_bounds, upper_bounds);

    rand_engine_t rand_engine(settings.rng_seed_value);

    // parallelization setup

#ifdef MCMC_USE_OPENMP
    int omp_n_threads = 1;
    
    if (settings.mala_settings.omp_n_threads > 0) {
        omp_n_threads = settings.mala_settings.omp_n_threads;
    } else {
        omp_n_threads = std::max(1, static_cast<int>(omp_get_max_threads()) / 2); // OpenMP often detects the number of virtual/logical cores, not physical cores
    }
#endif

    //
    // lambda function for the (possibly transformed) target kernel and its gradient

    std::function<fp_t (const ColVec_t& vals_inp, ColVec_t* grad_out, void* box_data)> box_log_kernel \
    = [target_log_kernel, vals_bound, bounds_type, lower_bounds, upper_bounds] (const ColVec_t& vals_inp, ColVec_t* grad_out, void* target_data) \
    -> fp_t
    {
        if (vals_bound) {
            ColVec_t vals_inv_trans = inv_transform(vals_inp, bounds_type, lower_bounds, upper_bounds);

            fp_t lp;

            if (grad_out) {
                ColVec_t grad_obj(BMO_MATOPS_SIZE(vals_inp));

                lp = target_log_kernel(vals_inv_trans, &grad_obj, target_data);

                // chain rule: d/d phi = (d theta / d phi) * (d/ d theta) + d log|d theta / d phi| / d phi

                const ColVec_t jacob_diag = forward_jacobian_diag(vals_inp, bounds_type, lower_bounds, upper_bounds);
                const ColVec_t log_j_grad = log_jacobian_grad(vals_inp, bounds_type, lower_bounds, upper_bounds);

                *grad_out = BMO_MATOPS_HADAMARD_PROD(jacob_diag, grad_obj) + log_j_grad;
            } else {
                lp = target_log_kernel(vals_inv_trans, nullptr, target_data);
            }

            return lp + log_jacobian(vals_inp, bounds_type, lower_bounds, upper_bounds);
        } else {
            return target_log_kernel(vals_inp, grad_out, target_data);
        }
    };

    //
    // setup

    ColVec_t first_draw = initial_vals;

    if (vals_bound) { // should we transform the parameters?
        first_draw = transform(initial_vals, bounds_type, lower_bounds, upper_bounds);
    }

    BMO_MATOPS_SET_SIZE(draws_out, n_keep_draws, n_vals);

    ColVec_t prev_grad(n_vals);

    fp_t prev_LP = box_log_kernel(first_draw, &prev_grad, target_data);

    ColVec_t prev_mean = first_draw + (step_size_sq / 2) * (precond_matrix * prev_grad);

    ColVec_t prev_draw = first_draw;
    ColVec_t new_draw  = first_draw;

    //

    size_t n_accept = 0;
    ColVec_t rand_vec(n_vals);
    ColVec_t prop_grad(n_vals);
    ColVec_t prop_mean(n_vals);

    for (size_t draw_ind = 0; draw_ind < n_total_draws; ++draw_ind) {
        bmo::stats::internal::rnorm_vec_inplace<fp_t>(n_vals, rand_engine, rand_vec);

        new_draw = prev_mean + step_size * (sqrt_precond_matrix * rand_vec);

        const fp_t prop_LP = box_log_kernel(new_draw, &prop_grad, target_data);

        //

        fp_t comp_val = neginf;

        if (std::isfinite(prop_LP)) {
            prop_mean = new_draw + (step_size_sq / 2) * (precond_matrix * prop_grad);

            comp_val = prop_LP - prev_LP + mala_prop_adjustment(new_draw, prev_draw, prop_mean, prev_mean, prop_cov_matrix);

            if (std::isnan(comp_val)) {
                comp_val = neginf;
            }

            comp_val = std::min(fp_t(0.0), comp_val);
        }

        const fp_t z = bmo::stats::runif<fp_t>(rand_engine);

        if (z < std::exp(comp_val)) {
            prev_draw = new_draw;
            prev_LP   = prop_LP;
            prev_mean = prop_mean;

            if (draw_ind >= n_burnin_draws) {
                draws_out.row(draw_ind - n_burnin_draws) = BMO_MATOPS_TRANSPOSE(new_draw);
                n_accept++;
            }
        } else {
            if (draw_ind >= n_burnin_draws) {
                draws_out.row(draw_ind - n_burnin_draws) = BMO_MATOPS_TRANSPOSE(prev_draw);
            }
        }
    }

    success = true;

    //

    if (vals_bound) {
#ifdef MCMC_USE_OPENMP
        #pragma omp parallel for num_threads(omp_n_threads)
#endif
        for (size_t draw_ind = 0; draw_ind < n_keep_draws; ++draw_ind) {
            draws_out.row(draw_ind) = inv_transform<RowVec_t>(draws_out.row(draw_ind), bounds_type, lower_bounds, upper_bounds);
        }
    }

    if (settings_inp) {
        settings_inp->mala_settings.n_accept_draws = n_accept;
    }

    //

    return success;
}

// wrappers

mcmclib_inline
bool
mcmc::mala(
    const ColVec_t& initial_vals, 
    std::function<fp_t (const ColVec_t& vals_inp, ColVec_t* grad_out, void* target_data)> target_log_kernel, 
    Mat_t& draws_out, 
    void* target_data
)
{
    return internal::mala_impl(initial_vals,target_log_kernel,draws_out,target_data,nullptr);
}

mcmclib_inline
bool
mcmc::mala(
    const ColVec_t& initial_vals, 
    std::function<fp_t (const ColVec_t& vals_inp, ColVec_t* grad_out, void* target_data)> target_log_kernel,
    Mat_t& draws_out, 
    void* target_data, 
    algo_settings_t& settings
)
{
    return internal::mala_impl(initial_vals,target_log_kernel,draws_out,target_data,&settings);
}
