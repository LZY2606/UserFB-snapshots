#include "render/wave_material.h"

#include <math.h>
#include <stdint.h>

/*
 * Per-fragment wave shading. The field query is performed exactly once and
 * its F drives the color ramp while its G drives the filtered perturbation
 * normal; there is no second, unfiltered gradient path.
 */

#define WAVE_LIGHT_X (-8.0)
#define WAVE_LIGHT_Y (5.0)
#define WAVE_LIGHT_Z (5.0)

void wave_material_defaults(WaveMaterial *wm) {
  if (wm == NULL)
    return;
  wm->field = NULL;
  wm->low[0] = 0.0;
  wm->low[1] = 0.0;
  wm->low[2] = 0.0;
  wm->high[0] = 1.0;
  wm->high[1] = 1.0;
  wm->high[2] = 1.0;
  wm->gain = 1.0;
  wm->bump = 1.0;
  wm->tol_value = 1.0e-5;
  wm->tol_gradient = 1.0e-5;
}

static int wm_unit_interval(double v) {
  return isfinite(v) && v >= 0.0 && v <= 1.0;
}

int wave_material_config_valid(const WaveMaterial *cfg) {
  int c;
  if (cfg == NULL)
    return 0;
  /* A NULL field means "unbound" and is handled by the bind call; a config
   * that carries a field must have every parameter legal. */
  if (cfg->field == NULL)
    return 1;
  for (c = 0; c < 3; ++c) {
    if (!wm_unit_interval(cfg->low[c]) || !wm_unit_interval(cfg->high[c]))
      return 0;
  }
  if (!isfinite(cfg->gain) || cfg->gain < 0.0)
    return 0;
  if (!isfinite(cfg->bump))
    return 0;
  if (!isfinite(cfg->tol_value) || cfg->tol_value < 0.0)
    return 0;
  if (!isfinite(cfg->tol_gradient) || cfg->tol_gradient < 0.0)
    return 0;
  return 1;
}

/* Inverse of a 3x3 row-major matrix via cofactors. Returns 0 on success. */
static int wm_mat3_inverse(const double m[3][3], double inv[3][3]) {
  double a00 = m[0][0], a01 = m[0][1], a02 = m[0][2];
  double a10 = m[1][0], a11 = m[1][1], a12 = m[1][2];
  double a20 = m[2][0], a21 = m[2][1], a22 = m[2][2];
  double det = a00 * (a11 * a22 - a12 * a21) -
               a01 * (a10 * a22 - a12 * a20) +
               a02 * (a10 * a21 - a11 * a20);
  if (!isfinite(det) || det == 0.0)
    return -1;
  {
    double id = 1.0 / det;
    inv[0][0] = (a11 * a22 - a12 * a21) * id;
    inv[0][1] = (a02 * a21 - a01 * a22) * id;
    inv[0][2] = (a01 * a12 - a02 * a11) * id;
    inv[1][0] = (a12 * a20 - a10 * a22) * id;
    inv[1][1] = (a00 * a22 - a02 * a20) * id;
    inv[1][2] = (a02 * a10 - a00 * a12) * id;
    inv[2][0] = (a10 * a21 - a11 * a20) * id;
    inv[2][1] = (a01 * a20 - a00 * a21) * id;
    inv[2][2] = (a00 * a11 - a01 * a10) * id;
  }
  return 0;
}

static double wm_norm3(const double v[3]) {
  return sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

/* Reads the original texture color as normalized linear-channel values. The
 * pixel format is selected exactly as in pixel.c. */
static void wm_base_rgb01(Pixel p, double rgb[3], unsigned int *alpha) {
  *alpha = 255;
#ifdef PINGO_PIXEL_UINT8
  rgb[0] = rgb[1] = rgb[2] = (double)p.g / 255.0;
#elif defined(PINGO_PIXEL_RGB565)
  rgb[0] = (double)p.red / 31.0;
  rgb[1] = (double)p.green / 63.0;
  rgb[2] = (double)p.blue / 31.0;
#elif defined(PINGO_PIXEL_RGB888)
  rgb[0] = (double)p.r / 255.0;
  rgb[1] = (double)p.g / 255.0;
  rgb[2] = (double)p.b / 255.0;
#elif defined(PINGO_PIXEL_RGBA8888)
  rgb[0] = (double)p.r / 255.0;
  rgb[1] = (double)p.g / 255.0;
  rgb[2] = (double)p.b / 255.0;
  *alpha = p.a;
#else /* PINGO_PIXEL_BGRA8888 (the default) */
  rgb[0] = (double)p.r / 255.0;
  rgb[1] = (double)p.g / 255.0;
  rgb[2] = (double)p.b / 255.0;
  *alpha = p.a;
#endif
}

static uint8_t wm_to_byte(double channel_0_255) {
  if (!isfinite(channel_0_255) || channel_0_255 <= 0.0)
    return 0;
  if (channel_0_255 >= 255.0)
    return 255;
  return (uint8_t)channel_0_255; /* truncate, as the fixed pipeline does */
}

int wave_material_fragment(const WaveMaterial *wm,
                           const double P[3], const double Px[3],
                           const double Py[3], const double Nlocal[3],
                           const double Lin[3][3], double det_sign,
                           Pixel base, Pixel *out, WaveSample *sample) {
  double sigma[3][3];
  WaveSample local_sample;
  WaveSample *s;
  double f_value;
  double t;
  double tint[3];
  double base_rgb[3];
  double ng, g[3];
  double npert[3];
  double nlen;
  double inv_lin[3][3];
  double ncam[3];
  double nclen;
  double light[3];
  double light_len;
  double ndl;
  double shade;
  double final_rgb[3];
  unsigned int alpha;
  int c, i;
  int status;

  if (wm == NULL || wm->field == NULL || P == NULL || Px == NULL ||
      Py == NULL || Nlocal == NULL || Lin == NULL || out == NULL)
    return WAVE_NULL_ARGUMENT;
  if (!wave_material_config_valid(wm))
    return WAVE_INVALID_ATOM;

  s = sample != NULL ? sample : &local_sample;

  /* Pixel footprint covariance: the interpolation quotient's screen
   * derivatives, averaged over the pixel square (variance 1/12). */
  for (i = 0; i < 3; ++i) {
    int j;
    for (j = 0; j < 3; ++j)
      sigma[i][j] = (Px[i] * Px[j] + Py[i] * Py[j]) / 12.0;
  }

  status = wave_field_sample(wm->field, P, sigma, wm->tol_value,
                             wm->tol_gradient, s);
  if (status != WAVE_OK)
    return status;

  f_value = s->F;
  t = 0.5 + wm->gain * f_value;
  if (t < 0.0)
    t = 0.0;
  else if (t > 1.0)
    t = 1.0;

  for (c = 0; c < 3; ++c)
    tint[c] = (1.0 - t) * wm->low[c] + t * wm->high[c];

  wm_base_rgb01(base, base_rgb, &alpha);
  for (c = 0; c < 3; ++c)
    final_rgb[c] = tint[c] * base_rgb[c];

  /* Tangential gradient of the same filtered query: remove the component
   * along the local unit face normal. */
  ng = Nlocal[0] * s->G[0] + Nlocal[1] * s->G[1] + Nlocal[2] * s->G[2];
  for (i = 0; i < 3; ++i)
    g[i] = s->G[i] - Nlocal[i] * ng;

  for (i = 0; i < 3; ++i)
    npert[i] = Nlocal[i] - wm->bump * g[i];
  nlen = wm_norm3(npert);
  if (!isfinite(nlen) || nlen <= 0.0)
    return WAVE_OVERFLOW;
  for (i = 0; i < 3; ++i)
    npert[i] /= nlen;

  /* Normals transform by the inverse transpose of the position linear part.
   * The determinant sign restores the winding orientation of mirrored
   * instances, matching the cross product of the transformed vertex order. */
  if (wm_mat3_inverse(Lin, inv_lin) != 0)
    return WAVE_OVERFLOW;
  for (i = 0; i < 3; ++i) {
    ncam[i] = inv_lin[0][i] * npert[0] + inv_lin[1][i] * npert[1] +
              inv_lin[2][i] * npert[2];
    ncam[i] *= det_sign;
  }
  nclen = wm_norm3(ncam);
  if (!isfinite(nclen) || nclen <= 0.0)
    return WAVE_OVERFLOW;
  for (i = 0; i < 3; ++i)
    ncam[i] /= nclen;

  light[0] = WAVE_LIGHT_X;
  light[1] = WAVE_LIGHT_Y;
  light[2] = WAVE_LIGHT_Z;
  light_len = wm_norm3(light);
  for (i = 0; i < 3; ++i)
    light[i] /= light_len;

  ndl = ncam[0] * light[0] + ncam[1] * light[1] + ncam[2] * light[2];
  shade = (1.0 + ndl) * 0.5;
  if (shade < 0.0)
    shade = 0.0;
  else if (shade > 1.0)
    shade = 1.0;

  for (c = 0; c < 3; ++c)
    final_rgb[c] *= shade;

  *out = pixelFromRGBA(wm_to_byte(final_rgb[0] * 255.0),
                      wm_to_byte(final_rgb[1] * 255.0),
                      wm_to_byte(final_rgb[2] * 255.0), (uint8_t)alpha);
  return WAVE_OK;
}
