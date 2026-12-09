#include <gkyl_advection_kernels.h>
#include <gkyl_basis_ser_2x_p2_surfx2_eval_quad.h>
#include <gkyl_basis_ser_2x_p2_upwind_quad_to_modal.h>

// Optimized, mathematically identical implementation of the 2D serendipity
// p=2 y-direction advection surface kernel. Same face-quadrature formulation
// as advection_surfx_2x_ser_p2, with the normal/tangential coordinates
// exchanged. The velocity aux field stores the x component in coefficients
// [0,7] and the y component in [8,15], so the y block starts at offset 8.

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

// Face trace on a y-normal face: normal sign s (z1 = s), tangential t = z0.
static inline double
trace_y(const double *c, int s, double t)
{
  double t2 = t * t;
  return 0.5 * c[0] + SQRT3_2 * t * c[1] + SQRT3_2 * s * c[2] +
         1.5 * s * t * c[3] + SQRT5_4 * (3.0 * t2 - 1.0) * c[4] +
         SQRT5_2 * c[5] +
         SQRT15_4 * s * (3.0 * t2 - 1.0) * c[6] + SQRT15_2 * t * c[7];
}

// Values of the eight test basis functions on a y-face at (s, t).
static inline void
basis_y(int s, double t, double b[8])
{
  double p2 = 3.0 * t * t - 1.0;
  b[0] = 0.5;
  b[1] = SQRT3_2 * t;
  b[2] = SQRT3_2 * s;
  b[3] = 1.5 * s * t;
  b[4] = SQRT5_4 * p2;
  b[5] = SQRT5_2;
  b[6] = SQRT15_4 * s * p2;
  b[7] = SQRT15_2 * t;
}

// Reconstruct the orthonormal-1D ser-p2 modal max-speed polynomial at t.
static inline double
umax_h(const double umax[3], double t)
{
  double p2 = 0.5 * (3.0 * t * t - 1.0);
  return umax[0] * INV_SQRT2 + umax[1] * SQRT3_2M * t +
         umax[2] * SQRT5_2M * p2;
}

GKYL_CU_DH double
advection_surfy_2x_ser_p2(const double *w, const double *dxv, const double *ul,
  const double *uc, const double *ur, const double *fl, const double *fc,
  const double *fr, double *GKYL_RESTRICT out)
{
  (void)w;
  const double dx1 = 2.0 / dxv[1];
  const double *uly = ul + 8;
  const double *ucy = uc + 8;
  const double *ury = ur + 8;

  // C's lower y face (center orientation s = -1): lower cell's +y trace vs C's -y.
  {
    double uquad[3] = {
      fmax(fabs(ser_2x_p2_surfx2_eval_quad_node_0_r(uly)),
           fabs(ser_2x_p2_surfx2_eval_quad_node_0_l(ucy))),
      fmax(fabs(ser_2x_p2_surfx2_eval_quad_node_1_r(uly)),
           fabs(ser_2x_p2_surfx2_eval_quad_node_1_l(ucy))),
      fmax(fabs(ser_2x_p2_surfx2_eval_quad_node_2_r(uly)),
           fabs(ser_2x_p2_surfx2_eval_quad_node_2_l(ucy)))
    };
    double umax[3];
    ser_2x_p2_upwind_quad_to_modal(uquad, umax);
    const double k = dx1; // -s with s = -1
    for (int q = 0; q < 4; ++q) {
      double t = g4t[q], wt = g4w[q];
      double ua = trace_y(uly, +1, t);
      double ub = trace_y(ucy, -1, t);
      double fa = trace_y(fl, +1, t);
      double fb = trace_y(fc, -1, t);
      double uh = umax_h(umax, t);
      double flux = 0.5 * (ua * fa + ub * fb) + 0.5 * uh * (fa - fb);
      double b[8];
      basis_y(-1, t, b);
      for (int i = 0; i < 8; ++i)
        out[i] += k * wt * b[i] * flux;
    }
  }

  // C's upper y face (center orientation s = +1): C's +y trace vs upper cell's -y.
  {
    double uquad[3] = {
      fmax(fabs(ser_2x_p2_surfx2_eval_quad_node_0_r(ucy)),
           fabs(ser_2x_p2_surfx2_eval_quad_node_0_l(ury))),
      fmax(fabs(ser_2x_p2_surfx2_eval_quad_node_1_r(ucy)),
           fabs(ser_2x_p2_surfx2_eval_quad_node_1_l(ury))),
      fmax(fabs(ser_2x_p2_surfx2_eval_quad_node_2_r(ucy)),
           fabs(ser_2x_p2_surfx2_eval_quad_node_2_l(ury)))
    };
    double umax[3];
    ser_2x_p2_upwind_quad_to_modal(uquad, umax);
    const double k = -dx1; // -s with s = +1
    for (int q = 0; q < 4; ++q) {
      double t = g4t[q], wt = g4w[q];
      double ua = trace_y(ucy, +1, t);
      double ub = trace_y(ury, -1, t);
      double fa = trace_y(fc, +1, t);
      double fb = trace_y(fr, -1, t);
      double uh = umax_h(umax, t);
      double flux = 0.5 * (ua * fa + ub * fb) + 0.5 * uh * (fa - fb);
      double b[8];
      basis_y(+1, t, b);
      for (int i = 0; i < 8; ++i)
        out[i] += k * wt * b[i] * flux;
    }
  }

  return 0.0;
}
