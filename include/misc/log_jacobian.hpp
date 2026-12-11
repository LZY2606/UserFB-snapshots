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
 * log Jacobian adjustment
 */

inline
fp_t
log_jacobian(
    const ColVec_t& vals_trans_inp, 
    const ColVecInt_t& bounds_type, 
    const ColVec_t& lower_bounds, 
    const ColVec_t& upper_bounds
)
{
    const size_t n_vals = BMO_MATOPS_SIZE(bounds_type);

    fp_t ret_val = 0.0;

    for (size_t i = 0; i < n_vals; ++i) {
        switch (bounds_type(i)) {
            case 2: // lower bound only
                ret_val += vals_trans_inp(i);
                break;
            case 3: // upper bound only
                ret_val += - vals_trans_inp(i);
                break;
            case 4: // upper and lower bounds
                double exp_inp = std::exp(vals_trans_inp(i));
                if (std::isfinite(exp_inp)) {
                    ret_val += std::log(upper_bounds(i) - lower_bounds(i)) + vals_trans_inp(i) - 2 * std::log(1 + exp_inp);
                } else {
                    ret_val += std::log(upper_bounds(i) - lower_bounds(i)) - vals_trans_inp(i);
                }
                break;
        }
    }
    
    return ret_val;
}

//
// diagonal of the forward (inverse-transform) Jacobian: d theta_i / d phi_i,
// where theta denotes the bounded values and phi the transformed (unbounded) values

inline
ColVec_t
forward_jacobian_diag(
    const ColVec_t& vals_trans_inp,
    const ColVecInt_t& bounds_type,
    const ColVec_t& lower_bounds,
    const ColVec_t& upper_bounds
)
{
    const size_t n_vals = BMO_MATOPS_SIZE(bounds_type);

    ColVec_t ret_vec(n_vals);

    for (size_t i = 0; i < n_vals; ++i) {
        switch (bounds_type(i)) {
            case 1: // no bounds
                ret_vec(i) = 1.0;
                break;
            case 2: // lower bound only
                ret_vec(i) = std::exp(vals_trans_inp(i));
                break;
            case 3: // upper bound only
                ret_vec(i) = std::exp(-vals_trans_inp(i));
                break;
            case 4: { // upper and lower bounds
                // d theta / d phi = (upper - lower) / (4 cosh^2(phi/2))
                const fp_t cosh_half = std::cosh(vals_trans_inp(i) / fp_t(2));
                ret_vec(i) = (upper_bounds(i) - lower_bounds(i)) / (4 * cosh_half * cosh_half);
                break;
            }
        }
    }

    //

    return ret_vec;
}

//
// gradient of the log Jacobian adjustment with respect to the transformed values

inline
ColVec_t
log_jacobian_grad(
    const ColVec_t& vals_trans_inp,
    const ColVecInt_t& bounds_type,
    const ColVec_t& lower_bounds,
    const ColVec_t& upper_bounds
)
{
    const size_t n_vals = BMO_MATOPS_SIZE(bounds_type);

    ColVec_t ret_vec(n_vals);

    BMO_MATOPS_SET_VALUES_SCALAR(ret_vec, 0); // base case: no bounds imposed

    for (size_t i = 0; i < n_vals; ++i) {
        switch (bounds_type(i)) {
            case 2: // lower bound only
                ret_vec(i) = 1.0;
                break;
            case 3: // upper bound only
                ret_vec(i) = -1.0;
                break;
            case 4: // upper and lower bounds
                ret_vec(i) = - std::tanh(vals_trans_inp(i) / fp_t(2));
                break;
        }
    }

    //

    return ret_vec;
}
