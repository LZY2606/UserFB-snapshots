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
#include <cinolib/detail/multires_projection.h>

#include <cmath>
#include <stdexcept>
#include <Eigen/Dense>

namespace cinolib
{

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

MultiresProjection::MultiresProjection(const std::vector<Row>    & interpolation_rows,
                                       const std::vector<double> & masses)
    : rows(interpolation_rows), mass_diag(masses)
{
    if(rows.empty() || mass_diag.size() != rows.size())
        throw std::invalid_argument("MultiresProjection: invalid interpolation/mass sizes");

    n_fine   = uint(rows.size());
    n_coarse = 0;
    for(const Row & r : rows)
    {
        n_coarse = std::max(n_coarse, uint(r.col0 + 1));
        if(r.w1 != 0.0) n_coarse = std::max(n_coarse, uint(r.col1 + 1));
    }

    // Assemble the sparse midpoint interpolation matrix P.
    P.resize(n_fine, n_coarse);
    std::vector<Eigen::Triplet<double>> p_triplets;
    p_triplets.reserve(2 * n_fine);
    for(uint i = 0; i < n_fine; ++i)
    {
        const Row & r = rows[i];
        p_triplets.emplace_back(int(i), int(r.col0), r.w0);
        if(r.w1 != 0.0)
            p_triplets.emplace_back(int(i), int(r.col1), r.w1);
    }
    P.setFromTriplets(p_triplets.begin(), p_triplets.end());
    P.makeCompressed();

    // Diagonal lumped mass matrix, kept sparse as well. Every fine vertex
    // carries a strictly positive finite mass.
    Eigen::SparseMatrix<double> M(n_fine, n_fine);
    std::vector<Eigen::Triplet<double>> m_triplets;
    m_triplets.reserve(n_fine);
    for(uint i = 0; i < n_fine; ++i)
    {
        if(!std::isfinite(mass_diag[i]) || !(mass_diag[i] > 0.0))
            throw std::invalid_argument("MultiresProjection: masses must be finite and positive");
        m_triplets.emplace_back(int(i), int(i), mass_diag[i]);
    }
    M.setFromTriplets(m_triplets.begin(), m_triplets.end());

    // A = P^T M P. For a midpoint 1-to-4 subdivision this is a symmetric
    // positive definite matrix whose sparsity follows the coarse one-ring
    // graph; it never grows quadratically with the vertex count.
    Eigen::SparseMatrix<double> A =
        Eigen::SparseMatrix<double>(P.transpose()) * M * P;
    A_non_zeros = uint(A.nonZeros());

    // The numerical factorization is established exactly once, here.
    solver.compute(A);
    if(solver.info() != Eigen::Success)
        throw std::runtime_error("MultiresProjection: sparse SPD factorization failed");
    ++factorizations;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

std::vector<vec3d> MultiresProjection::project(const std::vector<vec3d> & fine) const
{
    if(fine.size() != n_fine)
        throw std::invalid_argument("MultiresProjection::project: size mismatch");

    Eigen::MatrixXd H(n_fine, 3);
    for(uint i = 0; i < n_fine; ++i)
        for(uint k = 0; k < 3; ++k)
            H(int(i), int(k)) = fine[i][k];

    // Weighted right hand side: b = P^T M H. M is diagonal, so scale rows.
    Eigen::MatrixXd MH = H;
    for(uint i = 0; i < n_fine; ++i)
        MH.row(int(i)) *= mass_diag[i];
    Eigen::MatrixXd rhs = Eigen::SparseMatrix<double>(P.transpose()) * MH;

    Eigen::MatrixXd C = solver.solve(rhs);
    if(solver.info() != Eigen::Success)
        throw std::runtime_error("MultiresProjection: sparse solve failed");

    std::vector<vec3d> coarse(n_coarse);
    for(uint j = 0; j < n_coarse; ++j)
        for(uint k = 0; k < 3; ++k)
            coarse[j][k] = C(int(j), int(k));
    return coarse;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

std::vector<vec3d> MultiresProjection::predict(const std::vector<vec3d> & coarse) const
{
    if(coarse.size() != n_coarse)
        throw std::invalid_argument("MultiresProjection::predict: size mismatch");

    std::vector<vec3d> fine(n_fine);
    for(uint i = 0; i < n_fine; ++i)
    {
        const Row & r = rows[i];
        fine[i] = r.w0 * coarse[r.col0];
        if(r.w1 != 0.0) fine[i] += r.w1 * coarse[r.col1];
    }
    return fine;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

double MultiresProjection::weighted_orthogonality(const std::vector<vec3d> & fine,
                                                  const std::vector<vec3d> & predicted) const
{
    if(fine.size() != n_fine || predicted.size() != n_fine)
        throw std::invalid_argument("MultiresProjection::weighted_orthogonality: size mismatch");

    // Relative weighted residual ||P^T M D|| / ||P^T M H||, accumulated over
    // the three coordinate columns. D = H - Q with Q the prediction. The
    // accumulation walks the sparse rows of P, so it stays linear in the
    // number of fine vertices.
    std::vector<vec3d> num_acc(n_coarse, vec3d(0, 0, 0));
    std::vector<vec3d> den_acc(n_coarse, vec3d(0, 0, 0));
    for(uint i = 0; i < n_fine; ++i)
    {
        const Row & r = rows[i];
        vec3d md = mass_diag[i] * (fine[i] - predicted[i]);
        vec3d mh = mass_diag[i] * fine[i];
        num_acc[r.col0] += r.w0 * md;
        den_acc[r.col0] += r.w0 * mh;
        if(r.w1 != 0.0)
        {
            num_acc[r.col1] += r.w1 * md;
            den_acc[r.col1] += r.w1 * mh;
        }
    }
    double num_sq = 0.0;
    double den_sq = 0.0;
    for(uint j = 0; j < n_coarse; ++j)
    {
        num_sq += num_acc[j].dot(num_acc[j]);
        den_sq += den_acc[j].dot(den_acc[j]);
    }
    if(den_sq <= 0.0) return num_sq <= 0.0 ? 0.0 : 1.0;
    return std::sqrt(num_sq / den_sq);
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

uint MultiresProjection::matrix_non_zeros() const
{
    return A_non_zeros;
}

}
