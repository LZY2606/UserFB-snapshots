/*################################################################################
  ##
  ##   Copyright (C) 2011-2023 Keith O'Hara
  ##
  ##   This file is part of the StatsLib C++ library.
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
 * Sample from a Gamma distribution
 * using the Marsaglia and Tsang method
 *
 * Robust fast generator (tiny-shape safe) lives in fast_rand_core.hpp.
 */

#include "fast_rand_core.hpp"

//
// scalar output

namespace internal
{

template<typename T>
statslib_inline
T
rgamma_compute(const T shape_par, const T scale_par, rand_engine_t& engine)
{
    if (!gamma_sanity_check(shape_par,scale_par)) {
        return STLIM<T>::quiet_NaN();
    }

    // shape == 0 is accepted by the legacy sanity check and is the
    // degenerate Gamma(0, scale) distribution at zero.
    if (shape_par == T(0)) {
        return T(0);
    }

    return fast_rand::gamma<T>(shape_par, scale_par, engine);
}

template<typename T1, typename T2, typename TC = common_return_t<T1,T2>>
statslib_constexpr
TC
rgamma_type_check(const T1 shape_par, const T2 scale_par, rand_engine_t& engine)
noexcept
{
    return rgamma_compute(static_cast<TC>(shape_par),static_cast<TC>(scale_par),engine);
}

}

template<typename T1, typename T2>
statslib_inline
common_return_t<T1,T2>
rgamma(const T1 shape_par, const T2 scale_par, rand_engine_t& engine)
{
    return internal::rgamma_type_check(shape_par,scale_par,engine);
}

template<typename T1, typename T2>
statslib_inline
common_return_t<T1,T2>
rgamma(const T1 shape_par, const T2 scale_par, ullint_t seed_val)
{
    rand_engine_t engine(seed_val);
    return rgamma(shape_par,scale_par,engine);
}

//
// vector/matrix output

namespace internal
{

#ifdef STATS_ENABLE_INTERNAL_VEC_FEATURES
template<typename T1, typename T2, typename rT>
statslib_inline
void
rgamma_vec(const T1 shape_par, const T2 scale_par, rand_engine_t& engine_0, 
           rT* __stats_pointer_settings__ vals_out, const ullint_t num_elem)
{
    RAND_DIST_FN_VEC(rgamma,vals_out,num_elem,engine_0,shape_par,scale_par);
}
#endif

#ifdef STATS_ENABLE_STDVEC_WRAPPERS
template<typename eT, typename T1, typename T2>
statslib_inline
void
rgamma_mat_check(std::vector<eT>& X, const T1 shape_par, const T2 scale_par, rand_engine_t& engine_0)
{
    STDVEC_RAND_DIST_FN(rgamma,shape_par,scale_par,engine_0);
}
#endif

#ifdef STATS_ENABLE_MATRIX_FEATURES
template<typename mT, typename T1, typename T2>
statslib_inline
void
rgamma_mat_check(mT& X, const T1 shape_par, const T2 scale_par, rand_engine_t& engine_0)
{
    MAIN_MAT_RAND_DIST_FN(rgamma,shape_par,scale_par,engine_0);
}
#endif

}

#ifdef STATS_ENABLE_INTERNAL_VEC_FEATURES
template<typename mT, typename T1, typename T2>
statslib_inline
mT
rgamma(const ullint_t n, const ullint_t k, const T1 shape_par, const T2 scale_par, rand_engine_t& engine)
{
    GEN_MAT_RAND_FN(rgamma_mat_check,shape_par,scale_par,engine);
}

template<typename mT, typename T1, typename T2>
statslib_inline
mT
rgamma(const ullint_t n, const ullint_t k, const T1 shape_par, const T2 scale_par, const ullint_t seed_val)
{
    rand_engine_t engine(seed_val);
    GEN_MAT_RAND_FN(rgamma_mat_check,shape_par,scale_par,engine);
}
#endif
