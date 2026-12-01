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
*********************************************************************************/
#ifndef CINO_MULTIRES_PROJECTION_H
#define CINO_MULTIRES_PROJECTION_H

#include <vector>
#include <Eigen/Sparse>
#include <cinolib/cino_inline.h>
#include <cinolib/geometry/vec_mat.h>

namespace cinolib
{

// Reusable sparse weighted least squares machinery shared by the offline
// multiresolution editing session. Given a midpoint interpolation matrix P
// (fine rows, coarse columns) and a diagonal lumped mass matrix M, it builds
// and numerically factors the SPD system
//
//     A = P^T M P
//
// exactly once. Any number of right hand sides can then be projected with
//
//     C = argmin || P C - H ||_M^2 = A^{-1} (P^T M H)
//
// without ever touching the numerical factorization again. Both P and A are
// stored sparsely: no matrix ever grows quadratically with the vertex count,
// and no finite penalty weights are used anywhere.
//
// This is a separate translation unit: the header never includes the .cpp.
//
class MultiresProjection
{
    public:

        // A row of the midpoint interpolation matrix P. Old vertices carry a
        // single identity entry; edge midpoint vertices carry two 1/2 entries.
        struct Row
        {
            uint   col0 = 0;
            uint   col1 = 0;     // equals col0 for identity rows
            double w0   = 1.0;
            double w1   = 0.0;   // zero for identity rows
        };

        MultiresProjection() = default;

        // Builds P (n_fine x n_coarse, one Row per fine vertex) and the
        // diagonal mass M (one positive entry per fine vertex), assembles
        // A = P^T M P and factors it once. Throws std::runtime_error if the
        // sparse SPD factorization fails.
        MultiresProjection(const std::vector<Row>    & interpolation_rows,
                           const std::vector<double> & masses);

        // Number of numerical factorizations performed so far. Construction
        // accounts for exactly one; solving never increases it.
        uint factorization_count() const { return factorizations; }

        uint num_coarse() const { return n_coarse; }
        uint num_fine()   const { return n_fine;   }

        // Solves A C = P^T (M H) for all three coordinates at once. The
        // factorization is reused; failure throws std::runtime_error.
        std::vector<vec3d> project(const std::vector<vec3d> & fine) const;

        // Applies P to coarse positions, returning the predicted fine mesh.
        std::vector<vec3d> predict(const std::vector<vec3d> & coarse) const;

        // Orthogonality check: ||P^T M D|| / ||P^T M H|| must be ~ zero.
        double weighted_orthogonality(const std::vector<vec3d> & fine,
                                      const std::vector<vec3d> & predicted) const;

        // Number of non zeros stored in the factored SPD matrix (for tests
        // that verify the storage stays sparse).
        uint matrix_non_zeros() const;

    private:

        uint n_coarse = 0;
        uint n_fine   = 0;
        uint A_non_zeros = 0;
        uint factorizations = 0;

        std::vector<Row>    rows;        // P, one row per fine vertex
        std::vector<double> mass_diag;   // M, one positive entry per fine vertex
        Eigen::SparseMatrix<double> P;   // n_fine x n_coarse
        Eigen::SimplicialLDLT<Eigen::SparseMatrix<double>> solver;
};

}

#endif // CINO_MULTIRES_PROJECTION_H
