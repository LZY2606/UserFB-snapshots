#pragma once

// Compact evaluation of the 2D serendipity p2 upwind (Rusanov) surface flux.
//
// The generated kernels in advection_surf{x,y}_2x_ser_p2.c expand the flux
// update into several hundred literal products of modal coefficients. The
// flux on a face is a pointwise product of the velocity trace and the field
// trace (both quadratic in the tangential coordinate), plus a Rusanov
// dissipation term with the projected node maximum of |u|. This header
// evaluates the same integrals in a factored form: face traces -> monomial
// coefficients -> products -> exact moments. It is algebraically identical to
// the generated kernels (only the floating-point association order differs).

#include <gkyl_advection_kernels.h>

// Trace of a 2D serendipity p2 field on the face at x = sgn (+1/-1), in the
// 1D orthonormal face basis {psi0, psi1, psi2} with
// psi0 = 1/sqrt(2), psi1 = sqrt(3/2) y, psi2 = sqrt(5/2) (3y^2-1)/2.
GKYL_CU_DH static inline void
ser2x_p2_trace_x(const double *f, double sgn, double *c)
{
  c[0] = 0.70710678118654752440 * f[0] + 1.22474487139158894066 * sgn * f[1] +
    1.58113883008418966556 * f[4];
  c[1] = 0.70710678118654752440 * f[2] + 1.22474487139158894066 * sgn * f[3] +
    1.58113883008418966556 * f[6];
  c[2] = 0.70710678118654752440 * f[5] + 1.22474487139158894066 * sgn * f[7];
}

// Same, on the face at y = sgn.
GKYL_CU_DH static inline void
ser2x_p2_trace_y(const double *f, double sgn, double *c)
{
  c[0] = 0.70710678118654752440 * f[0] + 1.22474487139158894066 * sgn * f[2] +
    1.58113883008418966556 * f[5];
  c[1] = 0.70710678118654752440 * f[1] + 1.22474487139158894066 * sgn * f[3] +
    1.58113883008418966556 * f[7];
  c[2] = 0.70710678118654752440 * f[4] + 1.22474487139158894066 * sgn * f[6];
}

// Face modal coefficients (psi basis) -> monomial coefficients of the quadratic
// trace polynomial m0 + m1 y + m2 y^2.
GKYL_CU_DH static inline void
ser2x_p2_to_mono(const double *c, double *m)
{
  m[0] = 0.70710678118654752440 * c[0] - 0.79056941504209493399 * c[2];
  m[1] = 1.22474487139158894066 * c[1];
  m[2] = 2.37170824512628480198 * c[2];
}

GKYL_CU_DH static inline double
ser2x_p2_peval(const double *m, double y)
{
  return m[0] + y * (m[1] + y * m[2]);
}

// Project 3 face quadrature-node values back onto the psi modal basis; this is
// exactly ser_2x_p2_upwind_quad_to_modal.
GKYL_CU_DH static inline void
ser2x_p2_uquad_to_modal(const double *q, double *a)
{
  a[0] = 0.39283710065919303900 * q[0] + 0.62853936105470914228 * q[1] +
    0.39283710065919303900 * q[2];
  a[1] = 0.52704627669472980942 * (q[2] - q[0]);
  a[2] = 0.35136418446315331212 * q[0] - 0.70272836892630662425 * q[1] +
    0.35136418446315331212 * q[2];
}

// Gauss-Legendre nodes at which the generated kernels sample |u| for the
// upwind speed.
GKYL_CU_DH static inline void
ser2x_p2_gnodes(double *y)
{
  y[0] = -0.77459666924148337704;
  y[1] = 0.0;
  y[2] = 0.77459666924148337704;
}

// Exact moments I_{k,p} = int_{-1}^{1} psi_k(y) y^p dy, p = 0..4.
GKYL_CU_DH static inline void
ser2x_p2_moments(const double *F, double *G)
{
  // psi0: 0.7071 * 2/(p+1)
  // psi1: 1.2247 * 2/(p+2)
  // psi2: 2.3717 * 2/(p+3) - 0.7906 * 2/(p+1)
  G[0] = 1.41421356237309504880 * F[0] + 0.47140452079103168293 * F[2] +
    0.28284271247461900976 * F[4];
  G[1] = 0.81649658092772603273 * F[1] + 0.48989794855663561964 * F[3];
  G[2] = 0.42163702135578389154 * F[2] + 0.36140316113360375440 * F[4];
}

// Flux polynomial F(y) = (1/2)(uL fL + uC fC) + (1/2) uMax (fL - fC), given
// monomial coefficients of the four face traces.
GKYL_CU_DH static inline void
ser2x_p2_face_flux(const double *mUL, const double *mFL, const double *mUC,
  const double *mFC, double *G)
{
  double y[3];
  ser2x_p2_gnodes(y);

  // projected node maximum of |u| on the two sides of the face
  double q[3];
  q[0] = fmax(fabs(ser2x_p2_peval(mUL, y[0])), fabs(ser2x_p2_peval(mUC, y[0])));
  q[1] = fmax(fabs(ser2x_p2_peval(mUL, y[1])), fabs(ser2x_p2_peval(mUC, y[1])));
  q[2] = fmax(fabs(ser2x_p2_peval(mUL, y[2])), fabs(ser2x_p2_peval(mUC, y[2])));

  double a[3], mU[3];
  ser2x_p2_uquad_to_modal(q, a);
  ser2x_p2_to_mono(a, mU);

  // combine: A = (uL + uMax)/2 multiplying fL, B = (uC - uMax)/2 multiplying fC
  double A[3], B[3];
  A[0] = 0.5 * (mUL[0] + mU[0]);
  A[1] = 0.5 * (mUL[1] + mU[1]);
  A[2] = 0.5 * (mUL[2] + mU[2]);
  B[0] = 0.5 * (mUC[0] - mU[0]);
  B[1] = 0.5 * (mUC[1] - mU[1]);
  B[2] = 0.5 * (mUC[2] - mU[2]);

  double Fa[5], Fb[5];
  Fa[0] = A[0] * mFL[0];
  Fa[1] = A[0] * mFL[1] + A[1] * mFL[0];
  Fa[2] = A[0] * mFL[2] + A[1] * mFL[1] + A[2] * mFL[0];
  Fa[3] = A[1] * mFL[2] + A[2] * mFL[1];
  Fa[4] = A[2] * mFL[2];

  Fb[0] = B[0] * mFC[0];
  Fb[1] = B[0] * mFC[1] + B[1] * mFC[0];
  Fb[2] = B[0] * mFC[2] + B[1] * mFC[1] + B[2] * mFC[0];
  Fb[3] = B[1] * mFC[2] + B[2] * mFC[1];
  Fb[4] = B[2] * mFC[2];

  double F[5];
  F[0] = Fa[0] + Fb[0];
  F[1] = Fa[1] + Fb[1];
  F[2] = Fa[2] + Fb[2];
  F[3] = Fa[3] + Fb[3];
  F[4] = Fa[4] + Fb[4];

  ser2x_p2_moments(F, G);
}
