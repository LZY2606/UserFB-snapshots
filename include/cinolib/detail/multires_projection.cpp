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
#include <cinolib/detail/multires_projection.h>

#include <cmath>
#include <string>

namespace cinolib
{
namespace detail
{

MultiresProjection::MultiresProjection()
{
}

MultiresProjection::MultiresProjection(const Eigen::SparseMatrix<double> & interpolation,
                                       const std::vector<double>        & mass)
{
    if(interpolation.rows()<=0 || interpolation.cols()<=0)
    {
        throw std::invalid_argument("MultiresProjection: empty interpolation operator");
    }
    if(mass.size()!=std::size_t(interpolation.rows()))
    {
        throw std::invalid_argument("MultiresProjection: mass vector size does not match interpolation rows");
    }
    for(double mi : mass)
    {
        if(!std::isfinite(mi) || mi<=0.0)
        {
            throw std::invalid_argument("MultiresProjection: mass entries must be finite and positive");
        }
    }

    P_ = interpolation;
    mass_ = Eigen::Map<const Eigen::VectorXd>(mass.data(), Eigen::Index(mass.size()));

    // A = P^T M P, stored sparsely. The explicit transpose keeps the analysis
    // matrix symmetric positive definite up to roundoff and avoids forming any
    // dense fine-level matrix.
    Eigen::SparseMatrix<double> M(Eigen::Index(mass.size()), Eigen::Index(mass.size()));
    std::vector<Eigen::Triplet<double>> triplets;
    triplets.reserve(mass.size());
    for(std::size_t i=0; i<mass.size(); ++i)
    {
        triplets.emplace_back(Eigen::Index(i), Eigen::Index(i), mass[i]);
    }
    M.setFromTriplets(triplets.begin(), triplets.end());

    Eigen::SparseMatrix<double> Pt = P_.transpose();
    Eigen::SparseMatrix<double> At = Pt * M;
    A_ = At * P_;

    factor_.compute(A_);
    factorization_ok_ = (factor_.info()==Eigen::Success);
    if(!factorization_ok_)
    {
        throw std::runtime_error("MultiresProjection: sparse factorization failed");
    }
}

Eigen::MatrixXd MultiresProjection::interpolate(const Eigen::MatrixXd & coarse) const
{
    if(coarse.rows()!=P_.cols())
    {
        throw std::invalid_argument("MultiresProjection: coarse input has wrong number of rows");
    }
    return Eigen::MatrixXd(P_ * coarse);
}

Eigen::MatrixXd MultiresProjection::solve(const Eigen::MatrixXd & fine) const
{
    if(!factorization_ok_)
    {
        throw std::runtime_error("MultiresProjection: solve requested before factorization");
    }
    if(fine.rows()!=P_.rows())
    {
        throw std::invalid_argument("MultiresProjection: fine input has wrong number of rows");
    }
    for(Eigen::Index i=0; i<fine.rows(); ++i)
    for(Eigen::Index j=0; j<fine.cols(); ++j)
    {
        if(!std::isfinite(fine(i,j)))
        {
            throw std::invalid_argument("MultiresProjection: fine input contains non-finite values");
        }
    }

    // P^T M H, with H = fine.
    Eigen::MatrixXd rhs = Eigen::MatrixXd(P_.transpose() * (mass_.asDiagonal() * fine));
    Eigen::MatrixXd coarse = factor_.solve(rhs);
    if(factor_.info()!=Eigen::Success)
    {
        throw std::runtime_error("MultiresProjection: sparse solve failed");
    }
    for(Eigen::Index i=0; i<coarse.rows(); ++i)
    for(Eigen::Index j=0; j<coarse.cols(); ++j)
    {
        if(!std::isfinite(coarse(i,j)))
        {
            throw std::runtime_error("MultiresProjection: sparse solve produced non-finite values");
        }
    }
    return coarse;
}

Eigen::MatrixXd MultiresProjection::weighted_normal_residual(const Eigen::MatrixXd & fine,
                                                             const Eigen::MatrixXd & coarse) const
{
    if(fine.rows()!=P_.rows() || coarse.rows()!=P_.cols())
    {
        throw std::invalid_argument("MultiresProjection: residual inputs have wrong sizes");
    }
    Eigen::MatrixXd Q = interpolate(coarse);
    Eigen::MatrixXd D = fine - Q;
    return Eigen::MatrixXd(P_.transpose() * (mass_.asDiagonal() * D));
}

}
}
