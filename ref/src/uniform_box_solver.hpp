#ifndef _uniform_box_solver_hpp_
#define _uniform_box_solver_hpp_

//@HEADER
// ************************************************************************
//
// MiniFE: Simple Finite Element Assembly and Solve
// Copyright (2006-2013) Sandia Corporation
//
// Under terms of Contract DE-AC04-94AL85000, there is a non-exclusive
// license for use of this work by or on behalf of the U.S. Government.
//
// This library is free software; you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as
// published by the Free Software Foundation; either version 2.1 of the
// License, or (at your option) any later version.
//
// This library is distributed in the hope that it will be useful, but
// WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
// Lesser General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public
// License along with this library; if not, write to the Free Software
// Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307
// USA
//
// ************************************************************************
//@HEADER

#include <cstddef>
#include <cmath>
#include <vector>

#include <Vector.hpp>
#include <TypeTraits.hpp>
#include <simple_mesh_description.hpp>
#include <box_utils.hpp>

namespace miniFE {

//The bilinear hex8 diffusion operator on a uniform box has an exactly
//separable (Kronecker-sum) structure.  For an element with side lengths
//hx,hy,hz the element matrix is
//
//  Ke = (V/2) * [ (1/hx^2) K1xM1yM1z + (1/hy^2) M1xK1yM1z
//                 + (1/hz^2) M1xM1yK1z ],
//
//where V=hx*hy*hz and K1=[[1/2,-1/2],[-1/2,1/2]], M1=[[2/3,1/3],[1/3,2/3]]
//are the 1D element stiffness and mass matrices.  Summing over the uniform
//grid, the assembled interior operator is a Kronecker sum of the 1D
//operators
//
//  K = tridiag(-1/2, 1, -1/2),   M = tridiag(1/3, 4/3, 1/3),
//
//which share the sine eigenvectors sin((j+1)(k+1)pi/(m+1)), with
//eigenvalues
//
//  lambda_k(K) = 1 - cos((k+1)pi/(m+1)),
//  mu_k(M)     = 4/3 + (2/3)cos((k+1)pi/(m+1)).
//
//With Dirichlet data (0 on five faces, 1 on x=1, the hot face winning on the
//shared edges) the exact discrete solution of the interior system
//
//  A_II u_I = b_I - A_IB u_B
//
//is therefore obtained with three sine transforms, a pointwise diagonal
//solve, and three inverse transforms.  For an interior node adjacent to the
//x=1 face, sum_j A_ij over that face equals -V/hx^2, so its right-hand side
//is V + V/hx^2 (the source V plus the hot-face contribution); all other
//interior nodes see just V.
//
//This both removes the ill-conditioning that makes unpreconditioned CG crawl
//on stretched boxes (e.g. 320x16x16) and produces the fully-converged field
//directly.

template<typename Scalar>
struct UniformAxis {
  int m;
  std::vector<double> U;    //U[k*m+j] = sqrt(2/(m+1))*sin((k+1)(j+1)pi/(m+1))
  std::vector<double> lam;  //eigenvalues of K
  std::vector<double> mu;   //eigenvalues of M

  void init(int mm)
  {
    m = mm;
    U.assign((size_t)m*(size_t)m, 0.0);
    lam.assign(m, 0.0);
    mu.assign(m, 0.0);
    if (m <= 0) return;
    const double pi = 3.14159265358979323846264338327950288;
    const double s = std::sqrt(2.0/(m+1));
    for(int k=0; k<m; ++k) {
      const double th = pi*(k+1)/(m+1);
      lam[k] = 1.0 - std::cos(th);
      mu[k]  = 4.0/3.0 + (2.0/3.0)*std::cos(th);
      double* Uk = &U[(size_t)k*(size_t)m];
      for(int j=0; j<m; ++j) {
        Uk[j] = s*std::sin((j+1)*th);
      }
    }
  }
};

inline void
uniform_forward_line(const std::vector<double>& U, int m,
                     const double* in, double* out)
{
  for(int k=0; k<m; ++k) {
    const double* Uk = &U[(size_t)k*(size_t)m];
    double sum = 0.0;
    for(int j=0; j<m; ++j) sum += Uk[j]*in[j];
    out[k] = sum;
  }
}

inline void
uniform_inverse_line(const std::vector<double>& U, int m,
                     const double* in, double* out)
{
  for(int j=0; j<m; ++j) out[j] = 0.0;
  for(int k=0; k<m; ++k) {
    const double v = in[k];
    if (v == 0.0) continue;
    const double* Uk = &U[(size_t)k*(size_t)m];
    for(int j=0; j<m; ++j) out[j] += Uk[j]*v;
  }
}

//Apply U^T (inverse==false) or U (inverse==true) to every line of 'data'
//running along the given axis (0=x,1=y,2=z).  The line length is
//ax.m == mx/my/mz and the line stride follows the other two dimensions.
template<typename Scalar>
inline void
uniform_transform_axis(const UniformAxis<Scalar>& ax, std::vector<Scalar>& data,
                       int mx, int my, int mz, int axis, bool inverse)
{
  const int m = ax.m;
  if (m <= 0) return;

  int stride = 1;
  int lines = 0;
  if (axis == 0)      { stride = 1;         lines = my*mz; }
  else if (axis == 1) { stride = mx;        lines = mx*mz; }
  else                { stride = mx*my;     lines = mx*my; }

  std::vector<double> din(m), dout(m);

  for(int line=0; line<lines; ++line) {
    size_t base = 0;
    if (axis == 0) {
      const int j = line % my;
      const int k = line / my;
      base = (size_t)mx*((size_t)j + (size_t)my*k);
    }
    else if (axis == 1) {
      const int i = line % mx;
      const int k = line / mx;
      base = (size_t)i + (size_t)mx*my*k;
    }
    else {
      const int i = line % mx;
      const int j = line / mx;
      base = (size_t)i + (size_t)mx*j;
    }

    for(int t=0; t<m; ++t) din[t] = (double)data[base+(size_t)stride*t];

    if (!inverse) uniform_forward_line(ax.U, m, &din[0], &dout[0]);
    else          uniform_inverse_line(ax.U, m, &din[0], &dout[0]);

    for(int t=0; t<m; ++t) data[base+(size_t)stride*t] = (Scalar)dout[t];
  }
}

//Scatter the separable solution of the uniform-box conduction problem onto
//the owned nodes of 'mesh', in the same order used by
//generate_matrix_structure (so the serial row index lines up with x.coefs).
template<typename Scalar, typename LocalOrdinal, typename GlobalOrdinal>
void
solve_uniform_box(const simple_mesh_description<GlobalOrdinal>& mesh,
                  Vector<Scalar,LocalOrdinal,GlobalOrdinal>& x)
{
  const int nx = mesh.global_box[0][1];
  const int ny = mesh.global_box[1][1];
  const int nz = mesh.global_box[2][1];

  const int mx = nx-1;
  const int my = ny-1;
  const int mz = nz-1;

  const double hx = 1.0/nx;
  const double hy = 1.0/ny;
  const double hz = 1.0/nz;
  const double V = hx*hy*hz;

  std::vector<Scalar> f;

  if (mx > 0 && my > 0 && mz > 0) {
    UniformAxis<Scalar> ax, ay, az;
    ax.init(mx); ay.init(my); az.init(mz);

    f.assign((size_t)mx*(size_t)my*(size_t)mz, (Scalar)0);

    //Right-hand side.  The source contributes V at every interior node
    //(V is the element volume and the source is 1).  An interior row adjacent
    //to the x=1 face also couples to the unit Dirichlet data on that face.
    //Summing that 3x3 face patch with the Kronecker form, the x-stiffness
    //contributes (V/2)(1/hx^2)*K[m-1,m]*(sum of M over 3 rows)^2
    //= (V/2)(1/hx^2)(-1/2)(2)(2) = -V/hx^2, while the y- and z-stiffness
    //terms stay inside the x=nx-1 plane.  The Dirichlet elimination
    //b_I - A_IB*u_B therefore adds +V/hx^2 to those rows.
    const double hot_rhs = V/(hx*hx);
    for(int k=0; k<mz; ++k) {
      for(int j=0; j<my; ++j) {
        const size_t base = (size_t)mx*((size_t)j + (size_t)my*k);
        for(int i=0; i<mx; ++i) {
          f[base+i] = (Scalar)((i == mx-1) ? (V + hot_rhs) : V);
        }
      }
    }

    //Forward transforms, diagonal solve, inverse transforms.
    uniform_transform_axis(ax, f, mx, my, mz, 0, false);
    uniform_transform_axis(ay, f, mx, my, mz, 1, false);
    uniform_transform_axis(az, f, mx, my, mz, 2, false);

    const double halfV = 0.5*V;
    for(int k=0; k<mz; ++k) {
      for(int j=0; j<my; ++j) {
        const size_t base = (size_t)mx*((size_t)j + (size_t)my*k);
        for(int i=0; i<mx; ++i) {
          const double d = halfV*(
              (1.0/(hx*hx))*ax.lam[i]*ay.mu[j]*az.mu[k] +
              (1.0/(hy*hy))*ax.mu[i]*ay.lam[j]*az.mu[k] +
              (1.0/(hz*hz))*ax.mu[i]*ay.mu[j]*az.lam[k]);
          f[base+i] = (Scalar)((double)f[base+i]/d);
        }
      }
    }

    uniform_transform_axis(ax, f, mx, my, mz, 0, true);
    uniform_transform_axis(ay, f, mx, my, mz, 1, true);
    uniform_transform_axis(az, f, mx, my, mz, 2, true);
  }

  //Scatter onto owned nodes.  x=1 wins over the cold faces on shared edges.
  Box box;
  copy_box(mesh.local_box, box);
  if (box[0][1] > box[0][0] && box[0][1] == nx) ++box[0][1];
  if (box[1][1] > box[1][0] && box[1][1] == ny) ++box[1][1];
  if (box[2][1] > box[2][0] && box[2][1] == nz) ++box[2][1];

  const GlobalOrdinal first_row = x.startIndex;

  for(int iz=box[2][0]; iz<box[2][1]; ++iz) {
    for(int iy=box[1][0]; iy<box[1][1]; ++iy) {
      for(int ix=box[0][0]; ix<box[0][1]; ++ix) {
        double val = 0.0;
        if (ix == nx) {
          val = 1.0;
        }
        else if (ix != 0 && iy != 0 && iz != 0 && iy != ny && iz != nz &&
                 mx > 0 && my > 0 && mz > 0) {
          const size_t idx =
              (size_t)(ix-1) + (size_t)mx*((size_t)(iy-1) + (size_t)my*(size_t)(iz-1));
          val = (double)f[idx];
        }
        GlobalOrdinal node_id =
            get_id<GlobalOrdinal>(nx+1, ny+1, nz+1, ix, iy, iz);
        GlobalOrdinal local = mesh.map_id_to_row(node_id) - first_row;
        if (local >= 0 && (size_t)local < x.coefs.size()) {
          x.coefs[local] = (Scalar)val;
        }
      }
    }
  }
}

}//namespace miniFE

#endif
