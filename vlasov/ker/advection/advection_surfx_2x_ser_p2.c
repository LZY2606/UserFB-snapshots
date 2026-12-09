#include <gkyl_advection_kernels.h>
#include <gkyl_basis_ser_2x_p2_surfx1_eval_quad.h>
#include <gkyl_basis_ser_2x_p2_upwind_quad_to_modal.h>

// Optimized, mathematically identical implementation of the 2D serendipity
// p=2 x-direction advection surface kernel. The generated expansion evaluates
// the face flux through dense modal contractions; here the same DG surface
// operator is evaluated from the face-trace polynomial maps with 4-point
// Gauss-Legendre quadrature (exact for the degree-6 surface integrands) and
// the same 3-node max-speed projection used by the generated kernel. The
// resulting out coefficients agree with the generated kernel to roundoff.

#define SQRT3_2 0.86602540378443864676
#define SQRT5_4 0.55901699437494742410
#define SQRT15_4 0.96824583655185422217
#define SQRT5_2 1.11803398874989484820
#define SQRT15_2 1.9364916731037084426
#define INV_SQRT2 0.70710678118654752440
#define SQRT3_2M 1.2247448713915890491
#define SQRT5_2M 1.5811388300841896660

// GL4 nodes/weights on [-1,1].
static const double g4t[4] = {-0.86113631159405259005, -0.33998104358485626480,
                              0.33998104358485626480, 0.86113631159405259005};
static const double g4w[4] = {0.34785484513745385701, 0.65214515486254614299,
                              0.65214515486254614299, 0.34785484513745385701};

// Face trace of a 2D ser-p2 modal field on an x-normal face: normal sign s
// (z0 = s), tangential coordinate t = z1.
static inline double
trace_x(const double *c, int s, double t)
{
  double t2 = t * t;
  return 0.5 * c[0] + SQRT3_2 * s * c[1] + SQRT3_2 * t * c[2] +
         1.5 * s * t * c[3] + SQRT5_2 * c[4] +
         SQRT5_4 * (3.0 * t2 - 1.0) * c[5] +
         SQRT15_2 * t * c[6] + SQRT15_4 * s * (3.0 * t2 - 1.0) * c[7];
}

// Values of the eight test basis functions on an x-face at (s, t).
static inline void
basis_x(int s, double t, double b[8])
{
  double p2 = 3.0 * t * t - 1.0;
  b[0] = 0.5;
  b[1] = SQRT3_2 * s;
  b[2] = SQRT3_2 * t;
  b[3] = 1.5 * s * t;
  b[4] = SQRT5_2;
  b[5] = SQRT5_4 * p2;
  b[6] = SQRT15_2 * t;
  b[7] = SQRT15_4 * s * p2;
}

// Reconstruct the orthonormal-1D ser-p2 modal max-speed polynomial at t.
// umax are the coefficients from ser_2x_p2_upwind_quad_to_modal in the
// orthonormal Legendre surface basis.
static inline double
umax_h(const double umax[3], double t)
{
  double p2 = 0.5 * (3.0 * t * t - 1.0);
  return umax[0] * INV_SQRT2 + umax[1] * SQRT3_2M * t +
         umax[2] * SQRT5_2M * p2;
}

GKYL_CU_DH double
advection_surfx_2x_ser_p2(const double *w, const double *dxv, const double *ul,
  const double *uc, const double *ur, const double *fl, const double *fc,
  const double *fr, double *GKYL_RESTRICT out)
{
  (void)w;
  const double dx1 = 2.0 / dxv[0];

  // C's left face (center orientation s = -1): L's +x trace vs C's -x trace.
  {
    double uquad[3] = {
      fmax(fabs(ser_2x_p2_surfx1_eval_quad_node_0_r(ul)),
           fabs(ser_2x_p2_surfx1_eval_quad_node_0_l(uc))),
      fmax(fabs(ser_2x_p2_surfx1_eval_quad_node_1_r(ul)),
           fabs(ser_2x_p2_surfx1_eval_quad_node_1_l(uc))),
      fmax(fabs(ser_2x_p2_surfx1_eval_quad_node_2_r(ul)),
           fabs(ser_2x_p2_surfx1_eval_quad_node_2_l(uc)))
    };
    double umax[3];
    ser_2x_p2_upwind_quad_to_modal(uquad, umax);
    const double k = dx1; // -s with s = -1
    for (int q = 0; q < 4; ++q) {
      double t = g4t[q], wt = g4w[q];
      double ua = trace_x(ul, +1, t);
      double ub = trace_x(uc, -1, t);
      double fa = trace_x(fl, +1, t);
      double fb = trace_x(fc, -1, t);
      double uh = umax_h(umax, t);
      double flux = 0.5 * (ua * fa + ub * fb) + 0.5 * uh * (fa - fb);
      double b[8];
      basis_x(-1, t, b);
      for (int i = 0; i < 8; ++i)
        out[i] += k * wt * b[i] * flux;
    }
  }

  // C's right face (center orientation s = +1): C's +x trace vs R's -x trace.
  {
    double uquad[3] = {
      fmax(fabs(ser_2x_p2_surfx1_eval_quad_node_0_r(uc)),
           fabs(ser_2x_p2_surfx1_eval_quad_node_0_l(ur))),
      fmax(fabs(ser_2x_p2_surfx1_eval_quad_node_1_r(uc)),
           fabs(ser_2x_p2_surfx1_eval_quad_node_1_l(ur))),
      fmax(fabs(ser_2x_p2_surfx1_eval_quad_node_2_r(uc)),
           fabs(ser_2x_p2_surfx1_eval_quad_node_2_l(ur)))
    };
    double umax[3];
    ser_2x_p2_upwind_quad_to_modal(uquad, umax);
    const double k = -dx1; // -s with s = +1
    for (int q = 0; q < 4; ++q) {
      double t = g4t[q], wt = g4w[q];
      double ua = trace_x(uc, +1, t);
      double ub = trace_x(ur, -1, t);
      double fa = trace_x(fc, +1, t);
      double fb = trace_x(fr, -1, t);
      double uh = umax_h(umax, t);
      double flux = 0.5 * (ua * fa + ub * fb) + 0.5 * uh * (fa - fb);
      double b[8];
      basis_x(+1, t, b);
      for (int i = 0; i < 8; ++i)
        out[i] += k * wt * b[i] * flux;
    }
  }

  return 0.0;
}
