/********************************************************************************
*  This file is part of CinoLib                                                 *
*  Copyright(C) 2024: Marco Livesu                                              *
*                                                                               *
*  The MIT License                                                              *
*                                                                               *
*  Permission is hereby granted, free of charge, to any person obtaining a      *
*  copy of this software and associated documentation files (the "Software"),   *
*  to deal in the Software without restriction, including without limitation    *
*  the rights to use, copy, modify, merge, publish, distribute, sublicense,     *
*  and/or sell copies of the Software, and to permit persons to whom the        *
*  Software is furnished to do so, subject to the following conditions:         *
*                                                                               *
*  The above copyright notice and this permission notice shall be included in   *
*  all copies or substantial portions of the Software.                          *
*                                                                               *
*  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR   *
*  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,     *
*  FITNESS FOR A PARTICULAR PURPOSE AND NON INFRINGEMENT. IN NO EVENT SHALL THE *
*  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER       *
*  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING      *
*  FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS *
*  IN THE SOFTWARE.                                                             *
*                                                                               *
*  Author(s):                                                                   *
*                                                                               *
*     Marco Livesu (marco.livesu@gmail.com)                                     *
*     http://pers.ge.imati.cnr.it/livesu/                                       *
*                                                                               *
*     Italian National Research Council (CNR)                                   *
*     Institute for Applied Mathematics and Information Technologies (IMATI)    *
*     Via de Marini, 6                                                          *
*     16149 Genoa,                                                              *
*     Italy                                                                     *
*********************************************************************************/
#ifndef CINO_MULTIRES_PROJECTION_H
#define CINO_MULTIRES_PROJECTION_H

#include <cstddef>
#include <stdexcept>
#include <vector>
#include <Eigen/Core>
#include <Eigen/SparseCore>
#include <Eigen/SparseCholesky>

namespace cinolib
{
namespace detail
{

// A reusable, sparse analysis system for a single level of a multiresolution
// hierarchy.
//
// Given a midpoint interpolation operator P (n_fine x n_coarse), where the old
// vertices carry identity rows and every edge midpoint carries the two 1/2
// weights of its parent edge endpoints, and a fixed per-fine-vertex mass vector
// m, this class owns the normal-equation matrix
//
//     A = P^T * M * P     (M = diag(m))
//
// together with the sparse Cholesky factorization of A. The factorization is
// computed exactly once, in the constructor, and is reused by every subsequent
// call to solve()/weighted_normal_residual(). No dense n_fine x n_fine matrix is
// ever built (A is stored as an Eigen::SparseMatrix).
//
// The least-squares problem solved per Cartesian coordinate is
//
//     C = argmin_C sum_i m_i * || (P C - H)_i ||^2
//
// whose normal equations are A C = P^T M H. The residual D = H - P C satisfies
// P^T M D = 0 up to solver accuracy by construction.
//
class MultiresProjection
{
    public:

        MultiresProjection();

        // Builds A and computes its (unique) numerical factorization. Throws
        // std::invalid_argument if the inputs are empty or size inconsistent,
        // and std::runtime_error if the factorization fails.
        MultiresProjection(const Eigen::SparseMatrix<double> & interpolation,
                           const std::vector<double>        & mass);

        std::size_t fine_size  () const { return std::size_t(P_.rows()); }
        std::size_t coarse_size() const { return std::size_t(P_.cols()); }

        bool factorization_succeeded() const { return factorization_ok_; }

        // Q = P * C. `coarse` is n_coarse x k (k arbitrary, typically 3).
        Eigen::MatrixXd interpolate(const Eigen::MatrixXd & coarse) const;

        // Least-squares solve of P C = H, returning C (n_coarse x k).
        // `fine` is n_fine x k with the same number of columns.
        // Throws std::runtime_error if the system is not factorized or if the
        // solution contains non-finite values.
        Eigen::MatrixXd solve(const Eigen::MatrixXd & fine) const;

        // Returns P^T * M * (H - P C), the mass-weighted projection residual.
        // A successful solve makes this numerically zero.
        Eigen::MatrixXd weighted_normal_residual(const Eigen::MatrixXd & fine,
                                                 const Eigen::MatrixXd & coarse) const;

        const Eigen::SparseMatrix<double> & interpolation()      const { return P_;    }
        const Eigen::SparseMatrix<double> & analysis_matrix()    const { return A_;    }
        const Eigen::VectorXd             & mass()               const { return mass_; }

    private:

        Eigen::SparseMatrix<double> P_;
        Eigen::SparseMatrix<double> A_;
        Eigen::VectorXd             mass_;
        Eigen::SimplicialLDLT<Eigen::SparseMatrix<double>> factor_;
        bool factorization_ok_ = false;
};

}
}

#endif // CINO_MULTIRES_PROJECTION_H
