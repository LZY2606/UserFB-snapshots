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
 * Metropolis-adjusted Langevin algorithm
 */

#ifndef _mcmc_mala_IPP
#define _mcmc_mala_IPP

// 

inline
fp_t
mala_prop_adjustment(
    const ColVec_t& prop_vals,
    const ColVec_t& prev_vals,
    const ColVec_t& prop_mean,
    const ColVec_t& prev_mean,
    const Mat_t& prop_cov
)
{
    // log q(prev | prop) - log q(prop | prev), with q(.) a Gaussian of covariance prop_cov

    return stats_mcmc::dmvnorm(prev_vals, prop_mean, prop_cov, true) \
           - stats_mcmc::dmvnorm(prop_vals, prev_mean, prop_cov, true);
}

#endif
