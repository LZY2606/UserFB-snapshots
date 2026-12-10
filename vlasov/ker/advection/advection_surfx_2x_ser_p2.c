#include <gkyl_advection_kernels.h>
#include <advection_surf_2x_ser_p2_compact.h>

// Upwind (Rusanov) surface flux in x for the 2D serendipity p2 basis.
//
// Equivalent to the fully expanded generated form, but evaluated via factored
// face-trace polynomials (see advection_surf_2x_ser_p2_compact.h).
GKYL_CU_DH double
advection_surfx_2x_ser_p2(const double *w, const double *dxv, const double *ul,
  const double *uc, const double *ur, const double *fl, const double *fc,
  const double *fr, double *GKYL_RESTRICT out)
{
  const double dx1 = 2.0 / dxv[0];
  const double *ul_0 = &ul[0];
  const double *uc_0 = &uc[0];
  const double *ur_0 = &ur[0];

  // left interface: left cell at x = +1, center cell at x = -1
  double mUl[3], mFl[3], mUc[3], mFc[3];
  {
    double c[3];
    ser2x_p2_trace_x(ul_0, 1.0, c);
    ser2x_p2_to_mono(c, mUl);
    ser2x_p2_trace_x(fl, 1.0, c);
    ser2x_p2_to_mono(c, mFl);
    ser2x_p2_trace_x(uc_0, -1.0, c);
    ser2x_p2_to_mono(c, mUc);
    ser2x_p2_trace_x(fc, -1.0, c);
    ser2x_p2_to_mono(c, mFc);
  }
  double Ghat_l[3];
  ser2x_p2_face_flux(mUl, mFl, mUc, mFc, Ghat_l);

  // right interface: center cell at x = +1, right cell at x = -1
  double mUcr[3], mFcr[3], mUr[3], mFr[3];
  {
    double c[3];
    ser2x_p2_trace_x(uc_0, 1.0, c);
    ser2x_p2_to_mono(c, mUcr);
    ser2x_p2_trace_x(fc, 1.0, c);
    ser2x_p2_to_mono(c, mFcr);
    ser2x_p2_trace_x(ur_0, -1.0, c);
    ser2x_p2_to_mono(c, mUr);
    ser2x_p2_trace_x(fr, -1.0, c);
    ser2x_p2_to_mono(c, mFr);
  }
  double Ghat_r[3];
  ser2x_p2_face_flux(mUcr, mFcr, mUr, mFr, Ghat_r);

  out[0] += (0.70710678118654752440 * Ghat_l[0] -
             0.70710678118654752440 * Ghat_r[0]) * dx1;
  out[1] += -1.22474487139158894066 * (Ghat_r[0] + Ghat_l[0]) * dx1;
  out[2] += (0.70710678118654752440 * Ghat_l[1] -
             0.70710678118654752440 * Ghat_r[1]) * dx1;
  out[3] += -1.22474487139158894066 * (Ghat_r[1] + Ghat_l[1]) * dx1;
  out[4] += (1.58113883008418966556 * Ghat_l[0] -
             1.58113883008418966556 * Ghat_r[0]) * dx1;
  out[5] += (0.70710678118654752440 * Ghat_l[2] -
             0.70710678118654752440 * Ghat_r[2]) * dx1;
  out[6] += (1.58113883008418966556 * Ghat_l[1] -
             1.58113883008418966556 * Ghat_r[1]) * dx1;
  out[7] += -1.22474487139158894066 * (Ghat_r[2] + Ghat_l[2]) * dx1;

  return 0.;
}
