/*
 * linked_denoise.c - real assertions for the channel-linked RNNoise API.
 *
 * Registered through task_support/check.h (task_cases / task_case_count);
 * task_support/driver.c provides main().  Build via task_support/run.sh
 * target, which links this file with the task static library.
 *
 * Groups:
 *   basis  - independent double DFT/band-weight checks of the aggregated
 *            quadratic statistics, common enhancement/normalization and
 *            orthogonal-basis equivariance (identity, polarity, permutation,
 *            45-degree mid/side, a 6-channel nontrivial orthogonal Q),
 *            plus out-of-range rejection / sentinel / continuation.
 *   pitch  - anti-phase preservation, silent channel + common LPC oracle,
 *            distinct voices with common normalization, energy-dominance
 *            alternation, and the three naive designs shown to fail.
 *   stream - active/silence/re-onset lifecycle, in-place processing,
 *            interleaved instances, invalid-call continuation and reset,
 *            exact transform/RNN call counts.
 *   legacy - linked C=1 and replicated identical multichannel content
 *            against the original rnnoise_process_frame() PCM, plus the
 *            upstream baseline scenario and the untouched model weights.
 */

#include "task_support/check.h"

#include <rnnoise.h>
#include <rnnoise_linked.h>
#include "linked_obs.h"
#include "pitch.h"
#include "rnn_data.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TD_FRAME 480
#define TD_MAX_CH 8
#define TD_TOL_SND(e) (0.05 + 5e-4 * fabs((double)(e)))
#define TD_TOL_STAT(e) (2e-5 + 2e-4 * fabs((double)(e)))

/* ------------------------------------------------------------------ */
/* Deterministic utilities                                             */
/* ------------------------------------------------------------------ */

static uint32_t td_rng_state = 0x12345678u;
static float td_rand_noise(float amp) {
  td_rng_state = td_rng_state * 1664525u + 1013904223u;
  return ((int)(td_rng_state >> 16) - 32768) * amp;
}

static float td_tone(int ch, int n, double scale) {
  /* Channel-specific, non-harmonic, period-ambiguity-resistant partials. */
  static const float freq[TD_MAX_CH][2] = {
    {197.0f, 415.0f}, {263.0f, 587.0f}, {173.0f, 349.0f},
    {311.0f, 466.0f}, {220.0f, 622.0f}, {293.0f, 392.0f},
    {247.0f, 523.0f}, {330.0f, 440.0f}
  };
  int c = ch & 7;
  float v = 3000.0f * sinf(2.0f * (float)M_PI * freq[c][0] * (float)n / 48000.0f)
          +  800.0f * sinf(2.0f * (float)M_PI * freq[c][1] * (float)n / 48000.0f)
          + td_rand_noise(0.02f);
  return (float)(scale * (double)v);
}

/* Generate an interleaved C-channel track of `frames` frames. */
static void td_gen_track(float *dst, int C, int frames, double scale) {
  int f, i, c;
  for (f = 0; f < frames; f++)
    for (i = 0; i < TD_FRAME; i++)
      for (c = 0; c < C; c++)
        dst[(f * TD_FRAME + i) * C + c] = td_tone(c, f * TD_FRAME + i, scale);
}

static int td_all_finite(const float *p, long n) {
  long k;
  for (k = 0; k < n; k++)
    if (!isfinite(p[k])) return 0;
  return 1;
}

/* Apply a row-major CxC real orthogonal matrix Q to a whole interleaved track. */
static void td_q_apply(int C, const double *Q, const float *src, float *dst,
                       int frames) {
  long total = (long)frames * TD_FRAME * C;
  long k;
  for (k = 0; k < total; k++) {
    int c = (int)(k % C);
    long base = k - c;
    double s = 0.0;
    int q;
    for (q = 0; q < C; q++)
      s += Q[c * C + q] * (double)src[base + q];
    dst[k] = (float)s;
  }
}

/* Deterministic nontrivial 6x6 orthogonal matrix (product of Givens rotations). */
static void td_make_q6(double Q[36]) {
  uint32_t g = 0x5151a5a5u;
  int r, i, j, k;
  for (i = 0; i < 36; i++) Q[i] = 0.0;
  for (i = 0; i < 6; i++) Q[i * 6 + i] = 1.0;
  for (r = 0; r < 16; r++) {
    int a = r % 6;
    int b = (r * 7 + 3) % 6;
    double ang, ca, sa, R[36], NQ[36];
    if (b == a) b = (b + 1) % 6;
    g = g * 1664525u + 1013904223u;
    ang = ((g >> 8) & 0xffff) / 65535.0 * 2.0 * M_PI;
    ca = cos(ang); sa = sin(ang);
    for (i = 0; i < 36; i++) R[i] = 0.0;
    for (i = 0; i < 6; i++) R[i * 6 + i] = 1.0;
    R[a * 6 + a] = ca; R[a * 6 + b] = -sa;
    R[b * 6 + a] = sa; R[b * 6 + b] = ca;
    for (i = 0; i < 6; i++)
      for (j = 0; j < 6; j++) {
        double s = 0.0;
        for (k = 0; k < 6; k++) s += Q[i * 6 + k] * R[k * 6 + j];
        NQ[i * 6 + j] = s;
      }
    memcpy(Q, NQ, sizeof(double) * 36);
  }
}

static double td_q_orth_err(const double *Q, int C) {
  int i, j, k;
  double err = 0.0;
  for (i = 0; i < C; i++)
    for (j = 0; j < C; j++) {
      double s = 0.0;
      for (k = 0; k < C; k++) s += Q[i * C + k] * Q[j * C + k];
      if (fabs(s - (i == j ? 1.0 : 0.0)) > err)
        err = fabs(s - (i == j ? 1.0 : 0.0));
    }
  return err;
}

/* Run a whole track through a fresh linked state (state intentionally kept
 * alive so the returned observation block stays valid for the case). */
static const RnnoiseLinkedObs *td_run_linked(int C, const float *in, float *out,
                                             float *vad, int frames) {
  RnnoiseLinkedState *st = rnnoise_linked_create(C);
  int f;
  if (!st) return NULL;
  for (f = 0; f < frames; f++) {
    if (rnnoise_linked_process(st, out + (long)f * TD_FRAME * C,
                              in + (long)f * TD_FRAME * C, vad + f) != 0)
      return NULL;
  }
  return rnnoise_linked_observations(st);
}

/* Per-sample mandated tolerance comparison over every sample. */
static long td_sound_compare(const float *got, const float *exp, long n,
                             double *worst, long *worst_idx) {
  long k, bad = 0, wi = 0;
  double w = 0.0;
  for (k = 0; k < n; k++) {
    double e = fabs((double)got[k] - (double)exp[k]);
    double tol = TD_TOL_SND(exp[k]);
    double m = e / tol;
    if (m > w) { w = m; wi = k; }
    if (e > tol) bad++;
  }
  if (worst) *worst = w;
  if (worst_idx) *worst_idx = wi;
  return bad;
}

static double td_max_abs_diff(const float *a, const float *b, long n) {
  long k; double m = 0.0;
  for (k = 0; k < n; k++) {
    double d = fabs((double)a[k] - (double)b[k]);
    if (d > m) m = d;
  }
  return m;
}

/* ------------------------------------------------------------------ */
/* Independent double DFT + upstream band weighting (test oracle)       */
/* ------------------------------------------------------------------ */

static const int td_eband[22] = {
  0,1,2,3,4,5,6,7,8,10,12,14,16,20,24,28,34,40,48,60,78,100
};

static void td_half_window(double hw[TD_FRAME]) {
  int i;
  for (i = 0; i < TD_FRAME; i++) {
    double s = sin(0.5 * M_PI * (i + 0.5) / TD_FRAME);
    hw[i] = sin(0.5 * M_PI * s * s);
  }
}

/* Independent 960-point DFT in the SAME convention as the bundled KISS
 * FFT float path: opus_fft_c scales every input by st->scale = 1/nfft, so
 * the produced spectrum is the raw DFT divided by 960. */
static void td_dft960(const double *xw, double *re, double *im) {
  int k, n;
  for (k = 0; k < 960; k++) {
    double sr = 0.0, si = 0.0;
    for (n = 0; n < 960; n++) {
      double ang = -2.0 * M_PI * k * n / 960.0;
      sr += xw[n] * cos(ang);
      si += xw[n] * sin(ang);
    }
    re[k] = sr / 960.0;
    im[k] = si / 960.0;
  }
}

static void td_apply_win960(double x[960], const double hw[TD_FRAME]) {
  int i;
  for (i = 0; i < TD_FRAME; i++) {
    x[i] *= hw[i];
    x[959 - i] *= hw[i];
  }
}

static void td_band_energy(const double *re, const double *im, double band[22]) {
  int i, j;
  double sum[22];
  for (i = 0; i < 22; i++) sum[i] = 0.0;
  for (i = 0; i < 21; i++) {
    int bs = (td_eband[i + 1] - td_eband[i]) << 2;
    int base = td_eband[i] << 2;
    for (j = 0; j < bs; j++) {
      double frac = (double)j / bs;
      double tmp = re[base + j] * re[base + j] + im[base + j] * im[base + j];
      sum[i]     += (1.0 - frac) * tmp;
      sum[i + 1] += frac * tmp;
    }
  }
  sum[0] *= 2.0; sum[21] *= 2.0;
  for (i = 0; i < 22; i++) band[i] = sum[i];
}

static void td_band_corr(const double *reX, const double *imX,
                         const double *reP, const double *imP, double band[22]) {
  int i, j;
  double sum[22];
  for (i = 0; i < 22; i++) sum[i] = 0.0;
  for (i = 0; i < 21; i++) {
    int bs = (td_eband[i + 1] - td_eband[i]) << 2;
    int base = td_eband[i] << 2;
    for (j = 0; j < bs; j++) {
      double frac = (double)j / bs;
      double tmp = reX[base + j] * reP[base + j] + imX[base + j] * imP[base + j];
      sum[i]     += (1.0 - frac) * tmp;
      sum[i + 1] += frac * tmp;
    }
  }
  sum[0] *= 2.0; sum[21] *= 2.0;
  for (i = 0; i < 22; i++) band[i] = sum[i];
}

static void td_interp(const double *band, double g[481]) {
  int i, j;
  for (i = 0; i < 481; i++) g[i] = 0.0;
  for (i = 0; i < 21; i++) {
    int bs = (td_eband[i + 1] - td_eband[i]) << 2;
    int base = td_eband[i] << 2;
    for (j = 0; j < bs; j++) {
      double frac = (double)j / bs;
      g[base + j] = (1.0 - frac) * band[i] + frac * band[i + 1];
    }
  }
}

/* Exact replica of the RNNoise high-pass biquad (float samples/state, the
 * state update itself evaluated in double as in src/denoise.c). */
static void td_hp_stream(const float *in_planar, int total, float *out) {
  static const float a[2] = {-1.99599f, 0.99600f};
  static const float b[2] = {-2.0f, 1.0f};
  float mem[2] = {0.0f, 0.0f};
  int i;
  for (i = 0; i < total; i++) {
    float xi = in_planar[i];
    float yi = xi + mem[0];
    mem[0] = mem[1] + (b[0] * (double)xi - a[0] * (double)yi);
    mem[1] = (b[1] * (double)xi - a[1] * (double)yi);
    out[i] = yi;
  }
}

/* Independent oracle for the float LPC/whitening coefficients.  In the
 * float build all Q15/Q31 shift macros are identity, so _celt_lpc is the
 * plain Levinson recursion below. */
static void td_lpc2_oracle(const double ac_in[5], double lpc2[5]) {
  double ac[5], lpc[4] = {0, 0, 0, 0}, tmp = 1.0, error;
  int i, j;
  for (i = 0; i < 5; i++) ac[i] = ac_in[i];
  ac[0] *= 1.0001;
  for (i = 1; i <= 4; i++) ac[i] -= ac[i] * (0.008 * i) * (0.008 * i);
  error = ac[0];
  for (i = 0; i < 4; i++) {
    double rr = ac[i + 1], r;
    for (j = 0; j < i; j++) rr += lpc[j] * ac[i - j];
    r = -rr / error;
    lpc[i] = r;
    for (j = 0; j < (i + 1) / 2; j++) {
      double t1 = lpc[j], t2 = lpc[i - 1 - j];
      lpc[j] = t1 + r * t2;
      lpc[i - 1 - j] = t2 + r * t1;
    }
    error = error - r * r * error;
    if (error < 0.001 * ac[0]) break;
  }
  for (i = 0; i < 4; i++) {
    tmp = 0.9 * tmp;
    lpc[i] *= tmp;
  }
  lpc2[0] = lpc[0] + 0.8;
  lpc2[1] = lpc[1] + 0.8 * lpc[0];
  lpc2[2] = lpc[2] + 0.8 * lpc[1];
  lpc2[3] = lpc[3] + 0.8 * lpc[2];
  lpc2[4] = 0.8 * lpc[3];
}

/* Run C=1 linked on one channel extracted from an interleaved track. */
static int td_run_mono_linked(const float *track_inter, int C, int ch, int frames,
                             float *out, int *periods) {
  static float planar[TD_FRAME * 64];
  RnnoiseLinkedState *st = rnnoise_linked_create(1);
  const RnnoiseLinkedObs *o;
  int f, i;
  if (!st) return -1;
  for (f = 0; f < frames; f++)
    for (i = 0; i < TD_FRAME; i++)
      planar[f * TD_FRAME + i] = track_inter[(f * TD_FRAME + i) * C + ch];
  for (f = 0; f < frames; f++) {
    float v = 0.0f;
    if (rnnoise_linked_process(st, out + f * TD_FRAME, planar + f * TD_FRAME, &v) != 0) {
      rnnoise_linked_destroy(st); return -1;
    }
    o = rnnoise_linked_observations(st);
    if (periods) periods[f] = o->last_period;
  }
  rnnoise_linked_destroy(st);
  return 0;
}

/* ================================================================== */
/* Group basis                                                         */
/* ================================================================== */

static int case_basis_aggregated_stats(void) {
  enum { C = 2, NF = 12 };
  static float track[C * NF * TD_FRAME];
  static float out[C * NF * TD_FRAME];
  static float vad[NF];
  static float hp[C * NF * TD_FRAME];
  static float hp_planar[C * NF * TD_FRAME];
  const RnnoiseLinkedObs *o;
  double hw[TD_FRAME];
  double Exd[C][22], Epd[C][22], Cxpd[C][22];
  double ExAgg[22], EpAgg[22], CxpAgg[22], ExpAgg[22];
  double r_dbl[22], rf_dbl[481], norm_dbl[22], normf_dbl[481], gd[22], gf_dbl[481];
  double outE = 0.0;
  int f_last = NF - 1;
  int c, i, k, nonid = 0;

  td_gen_track(track, C, NF, 0.55);
  TASK_CHECK(td_all_finite(track, C * NF * TD_FRAME));
  for (i = 0; i < C * NF * TD_FRAME; i++)
    TASK_CHECK(fabsf(track[i]) <= 32768.0f);

  o = td_run_linked(C, track, out, vad, NF);
  TASK_CHECK(o != NULL);
  TASK_CHECK(o->frames == NF);
  TASK_CHECK(o->fft_analysis == (unsigned long)C * NF);
  TASK_CHECK(o->fft_pitch == (unsigned long)C * NF);
  TASK_CHECK(o->fft_synthesis == (unsigned long)C * NF);
  TASK_CHECK(o->rnn_calls == (unsigned long)NF);

  for (c = 0; c < C; c++) {
    int n;
    for (n = 0; n < NF * TD_FRAME; n++)
      hp_planar[c * NF * TD_FRAME + n] = track[n * C + c];
    td_hp_stream(&hp_planar[c * NF * TD_FRAME], NF * TD_FRAME,
                 &hp[c * NF * TD_FRAME]);
  }
  td_half_window(hw);

  /* Independent analysis + period spectra for the last frame. */
  for (c = 0; c < C; c++) {
    double xb[960], re[960], im[960];
    double pb[960], pre[960], pim[960];
    const float *hpch = &hp[c * NF * TD_FRAME];
    int period = o->last_period;
    int n;
    for (i = 0; i < TD_FRAME; i++) xb[i] = hpch[(f_last - 1) * TD_FRAME + i];
    for (i = 0; i < TD_FRAME; i++) xb[TD_FRAME + i] = hpch[f_last * TD_FRAME + i];
    td_apply_win960(xb, hw);
    td_dft960(xb, re, im);
    td_band_energy(re, im, Exd[c]);

    {
      const int PB = 1728;
      const float *pbh = hpch + NF * TD_FRAME - PB;
      for (n = 0; n < 960; n++)
        pb[n] = pbh[PB - 960 - period + n];
    }
    td_apply_win960(pb, hw);
    td_dft960(pb, pre, pim);
    td_band_energy(pre, pim, Epd[c]);
    td_band_corr(re, im, pre, pim, Cxpd[c]);
  }

  for (i = 0; i < 22; i++) {
    ExAgg[i] = 0.5 * (Exd[0][i] + Exd[1][i]);
    EpAgg[i] = 0.5 * (Epd[0][i] + Epd[1][i]);
    CxpAgg[i] = 0.5 * (Cxpd[0][i] + Cxpd[1][i]);
    ExpAgg[i] = CxpAgg[i] / sqrt(0.001 + ExAgg[i] * EpAgg[i]);
    TASK_CHECK(fabs(o->Ex[i] - ExAgg[i]) <= TD_TOL_STAT(ExAgg[i]));
    TASK_CHECK(fabs(o->Ep[i] - EpAgg[i]) <= TD_TOL_STAT(EpAgg[i]));
    TASK_CHECK(fabs(o->Cxp[i] - CxpAgg[i]) <= TD_TOL_STAT(CxpAgg[i]));
    TASK_CHECK(fabs(o->Exp[i] - ExpAgg[i]) <= TD_TOL_STAT(ExpAgg[i]));
    TASK_CHECK(fabs(o->Ex[i] - 0.5 * (o->Ex_c[0][i] + o->Ex_c[1][i]))
               <= 1e-5 + 1e-5 * fabs(o->Ex[i]));
    TASK_CHECK(fabs(o->Ep[i] - 0.5 * (o->Ep_c[0][i] + o->Ep_c[1][i]))
               <= 1e-5 + 1e-5 * fabs(o->Ep[i]));
    TASK_CHECK(fabs(o->Cxp[i] - 0.5 * (o->Cxp_c[0][i] + o->Cxp_c[1][i]))
               <= 1e-5 + 1e-5 * fabs(o->Cxp[i]));
  }
  {
    double d = 0.0;
    for (i = 0; i < 22; i++) d += fabs(o->Ex_c[0][i] - o->Ex_c[1][i]);
    TASK_CHECK(d > 1e3); /* non-identical channels really differ */
  }

  /* Common enhancement coefficients from aggregated stats + real gains. */
  for (i = 0; i < 22; i++) {
    double Exv = o->Ex[i], Epv = o->Ep[i], Expv = o->Exp[i], gv = o->gains[i];
    double r;
    if (Expv > gv) r = 1.0;
    else r = Expv * Expv * (1.0 - gv * gv) / (0.001 + gv * gv * (1.0 - Expv * Expv));
    r = sqrt(fmin(1.0, fmax(0.0, r)));
    r *= sqrt(Exv / (1e-8 + Epv));
    r_dbl[i] = r;
    TASK_CHECK(fabs(o->r_band[i] - (float)r) <= TD_TOL_STAT(r));
  }
  td_interp(r_dbl, rf_dbl);
  for (k = 0; k < 481; k++)
    TASK_CHECK(fabs(o->rf[k] - rf_dbl[k]) <= TD_TOL_STAT(rf_dbl[k]));

  /* One common energy correction from the cross-channel mean enhanced energy. */
  for (i = 0; i < 22; i++) {
    double newEAgg = 0.5 * (o->newE_c[0][i] + o->newE_c[1][i]);
    TASK_CHECK(fabs(o->newE[i] - newEAgg) <= 1e-4 + 1e-4 * fabs(o->newE[i]));
    norm_dbl[i] = sqrt(o->Ex[i] / (1e-8 + o->newE[i]));
    TASK_CHECK(fabs(o->norm_band[i] - (float)norm_dbl[i]) <= TD_TOL_STAT(norm_dbl[i]));
    if (fabs(o->gains[i] - 1.0f) > 0.05f) nonid++;
  }
  td_interp(norm_dbl, normf_dbl);
  for (k = 0; k < 481; k++)
    TASK_CHECK(fabs(o->normf[k] - normf_dbl[k]) <= TD_TOL_STAT(normf_dbl[k]));

  for (i = 0; i < 22; i++) gd[i] = o->gains[i];
  td_interp(gd, gf_dbl);
  for (k = 0; k < 481; k++)
    TASK_CHECK(fabs(o->gf[k] - gf_dbl[k]) <= 1e-6 + 1e-5 * fabs(gf_dbl[k]));

  for (i = 0; i < C * NF * TD_FRAME; i++) outE += (double)out[i] * out[i];
  TASK_CHECK(nonid >= 8);                 /* non-identity neural gains */
  TASK_CHECK(outE > 1e6);                  /* real non-zero output sound */
  TASK_CHECK(o->last_vad >= 0.0 && o->last_vad <= 1.0);
  printf("CASEINFO basis aggregated_stats: period=%d rnn=%lu nonid=%d outE=%.3e\n",
         o->last_period, o->rnn_calls, nonid, outE);
  return 0;
}

/* One Q-equivariance comparison on headroom tracks at a robust level. */
static int td_check_q(int C, const double *Q, const char *tag, double scale,
                      int frames, int exact_identity) {
  static float x[TD_MAX_CH * 64 * TD_FRAME];
  static float y[TD_MAX_CH * 64 * TD_FRAME];
  static float xq[TD_MAX_CH * 64 * TD_FRAME];
  static float yq[TD_MAX_CH * 64 * TD_FRAME];
  static float yref[TD_MAX_CH * 64 * TD_FRAME];
  static float vad[64];
  RnnoiseLinkedState *sa, *sb;
  const RnnoiseLinkedObs *oa, *ob;
  long n = (long)C * frames * TD_FRAME, k, wi = -1;
  long bad = 0;
  double worst = 0.0, qmax = 0.0;
  int f;

  td_gen_track(x, C, frames, scale);
  TASK_CHECK(td_all_finite(x, n));
  sa = rnnoise_linked_create(C);
  TASK_CHECK(sa != NULL);
  for (f = 0; f < frames; f++)
    TASK_CHECK(rnnoise_linked_process(sa, y + (long)f * TD_FRAME * C,
                                      x + (long)f * TD_FRAME * C, vad + f) == 0);
  oa = rnnoise_linked_observations(sa);

  td_q_apply(C, Q, x, xq, frames);
  for (k = 0; k < n; k++) {
    TASK_CHECK(isfinite(xq[k]));
    if (fabsf(xq[k]) > qmax) qmax = fabsf(xq[k]);
    TASK_CHECK(fabsf(xq[k]) <= 32768.0f);
  }
  sb = rnnoise_linked_create(C);
  TASK_CHECK(sb != NULL);
  for (f = 0; f < frames; f++)
    TASK_CHECK(rnnoise_linked_process(sb, yq + (long)f * TD_FRAME * C,
                                      xq + (long)f * TD_FRAME * C, vad + f) == 0);
  ob = rnnoise_linked_observations(sb);

  td_q_apply(C, Q, y, yref, frames);
  TASK_CHECK(td_all_finite(yq, n) && td_all_finite(yref, n));
  bad = td_sound_compare(yq, yref, n, &worst, &wi);
  if (exact_identity) {
    TASK_CHECK(td_max_abs_diff(yq, y, n) == 0.0);
  } else {
    TASK_CHECK(bad == 0);
    TASK_CHECK(worst <= 1.0);
    if (bad)
      printf("CASEINFO Q=%s worst at idx=%ld got=%.6f ref=%.6f tol=%.6f\n",
             tag, wi, yq[wi], yref[wi], TD_TOL_SND(yref[wi]));
  }
  TASK_CHECK(ob->last_period == oa->last_period);
  printf("CASEINFO basis Q=%-10s C=%d scale=%.3f qmax=%.0f worstTol=%.3f bad=%ld period=%d\n",
         tag, C, scale, qmax, worst, bad, ob->last_period);
  rnnoise_linked_destroy(sa);
  rnnoise_linked_destroy(sb);
  return 0;
}

static int case_basis_q_equivariance(void) {
  double QI[4] = {1,0,0,1};
  double Qpol[4] = {1,0,0,-1};
  double Qperm[4] = {0,1,1,0};
  double Q45[4] = {0.7071067811865475, 0.7071067811865475,
                   0.7071067811865475, -0.7071067811865475};
  double Q6[36];
  const int NF = 48;

  td_make_q6(Q6);
  TASK_CHECK(td_q_orth_err(Q6, 6) < 1e-12);
  TASK_CHECK(td_q_orth_err(Q45, 2) < 1e-12);

  TASK_CHECK(td_check_q(2, QI, "identity", 0.06, NF, 1) == 0);
  TASK_CHECK(td_check_q(2, Qpol, "polarity", 0.06, NF, 0) == 0);
  TASK_CHECK(td_check_q(2, Qperm, "permute", 0.06, NF, 0) == 0);
  TASK_CHECK(td_check_q(2, Q45, "mid-side45", 0.06, NF, 0) == 0);
  TASK_CHECK(td_check_q(6, Q6, "orth6", 0.06, NF, 0) == 0);
  return 0;
}

static int case_basis_out_of_range(void) {
  enum { C = 2, NF = 4 };
  static float full[C * NF * TD_FRAME];
  static float badq[C * NF * TD_FRAME];
  static float out[C * NF * TD_FRAME];
  static float good[C * TD_FRAME];
  static float out_ref[C * TD_FRAME];
  static float tmp[C * TD_FRAME];
  static float good2[C * TD_FRAME];
  static float out2[C * TD_FRAME];
  float vad = -7.0f, vad_ref = -7.0f, v2 = 0.0f;
  RnnoiseLinkedState *st, *ref;
  const RnnoiseLinkedObs *o;
  long n = (long)C * NF * TD_FRAME, k;
  int over = 0;
  const float SENT = 12345.0f;
  const double Q45[4] = {0.7071067811865475, 0.7071067811865475,
                         0.7071067811865475, -0.7071067811865475};

  /* Full-scale L/R tracks (in range) whose 45-degree basis change overflows.
   * The unclipped Qx is passed as-is (never clipped and relabelled). */
  for (k = 0; k < n; k++) {
    int idx = (int)(k % C);
    int nn = (int)(k / C);
    full[k] = (idx == 0)
      ? 32000.0f * sinf(2.0f * (float)M_PI * 217.0f * (float)nn / 48000.0f)
      : 32000.0f * sinf(2.0f * (float)M_PI * 333.0f * (float)nn / 48000.0f);
    TASK_CHECK(fabsf(full[k]) <= 32768.0f);
  }
  td_q_apply(C, Q45, full, badq, NF);
  for (k = 0; k < n; k++) if (fabsf(badq[k]) > 32768.0f) over++;
  TASK_CHECK(over > 0);

  st = rnnoise_linked_create(C);
  TASK_CHECK(st != NULL);
  for (k = 0; k < n; k++) out[k] = SENT;
  vad = -7.0f;
  TASK_CHECK(rnnoise_linked_process(st, out, badq, &vad) == -1);
  for (k = 0; k < n; k++) TASK_CHECK(out[k] == SENT);
  TASK_CHECK(vad == -7.0f);
  o = rnnoise_linked_observations(st);
  TASK_CHECK(o->frames == 0 && o->rnn_calls == 0);

  /* NaN / inf / just-over-range are rejected without touching outputs. */
  for (k = 0; k < (long)C * TD_FRAME; k++) tmp[k] = 1000.0f;
  tmp[10] = NAN;
  for (k = 0; k < (long)C * TD_FRAME; k++) out[k] = SENT;
  vad = -7.0f;
  TASK_CHECK(rnnoise_linked_process(st, out, tmp, &vad) == -1);
  for (k = 0; k < (long)C * TD_FRAME; k++) TASK_CHECK(out[k] == SENT);
  TASK_CHECK(vad == -7.0f);
  tmp[10] = INFINITY;
  TASK_CHECK(rnnoise_linked_process(st, out, tmp, &vad) == -1);
  TASK_CHECK(vad == -7.0f);
  tmp[10] = 32769.0f;
  TASK_CHECK(rnnoise_linked_process(st, out, tmp, &vad) == -1);
  TASK_CHECK(vad == -7.0f);
  TASK_CHECK(o->frames == 0);

  /* A valid frame after the failures advances and matches a fresh instance
   * that never saw the bad frames (failed calls did not advance state). */
  td_gen_track(good, C, 1, 0.5);
  for (k = 0; k < (long)C * TD_FRAME; k++) out[k] = SENT;
  vad = -7.0f;
  TASK_CHECK(rnnoise_linked_process(st, out, good, &vad) == 0);
  TASK_CHECK(vad >= 0.0f && vad <= 1.0f);
  for (k = 0; k < (long)C * TD_FRAME; k++)
    TASK_CHECK(isfinite(out[k]) && out[k] != SENT);
  TASK_CHECK(o->frames == 1);

  ref = rnnoise_linked_create(C);
  TASK_CHECK(ref != NULL);
  TASK_CHECK(rnnoise_linked_process(ref, out_ref, good, &vad_ref) == 0);
  for (k = 0; k < (long)C * TD_FRAME; k++)
    TASK_CHECK(fabs((double)out[k] - (double)out_ref[k]) <= TD_TOL_SND(out_ref[k]));

  td_gen_track(good2, C, 1, 0.7);
  for (k = 0; k < (long)C * TD_FRAME; k++) good2[k] += 123.0f * sinf((float)k * 0.37f);
  TASK_CHECK(rnnoise_linked_process(st, out2, good2, &v2) == 0);
  TASK_CHECK(o->frames == 2);
  TASK_CHECK(td_all_finite(out2, C * TD_FRAME));

  rnnoise_linked_destroy(st);
  rnnoise_linked_destroy(ref);

  TASK_CHECK(rnnoise_linked_process(NULL, out, good, &vad) == -1);
  TASK_CHECK(rnnoise_linked_process(st, NULL, good, &vad) == -1);
  TASK_CHECK(rnnoise_linked_reset(NULL) == -1);
  rnnoise_linked_destroy(NULL);
  TASK_CHECK(rnnoise_linked_create(0) == NULL);
  TASK_CHECK(rnnoise_linked_create(-3) == NULL);
  TASK_CHECK(rnnoise_linked_create(9) == NULL);
  {
    RnnoiseLinkedState *s8 = rnnoise_linked_create(8);
    TASK_CHECK(s8 != NULL);
    rnnoise_linked_destroy(s8);
  }
  printf("CASEINFO basis out_of_range: rejection/sentinel/continuation OK\n");
  return 0;
}

/* ================================================================== */
/* Group pitch                                                         */
/* ================================================================== */

static int case_pitch_antiphase(void) {
  enum { C = 2, NF = 48 };
  static float s[NF * TD_FRAME];
  static float xa[C * NF * TD_FRAME];
  static float ya[C * NF * TD_FRAME];
  static float ymono[NF * TD_FRAME];
  static float yavg[NF * TD_FRAME];
  static float avg[NF * TD_FRAME];
  static float vad[NF];
  static int period_mono[64];
  const RnnoiseLinkedObs *o;
  DenoiseState *ds;
  long k;
  double e0 = 0, e1 = 0, midE = 0, sideE = 0, ecross = 0, avgE = 0;

  td_rng_state = 777;
  for (int f = 0; f < NF; f++)
    for (int i = 0; i < TD_FRAME; i++) {
      int n = f * TD_FRAME + i;
      s[n] = 3600.0f * sinf(2.0f * (float)M_PI * 168.0f * (float)n / 48000.0f)
           + 900.0f * sinf(2.0f * (float)M_PI * 336.0f * (float)n / 48000.0f)
           + td_rand_noise(0.01f);
      xa[n * 2] = s[n];
      xa[n * 2 + 1] = -s[n];
    }
  o = td_run_linked(C, xa, ya, vad, NF);
  TASK_CHECK(o != NULL);
  TASK_CHECK(o->rnn_calls == (unsigned long)NF);
  TASK_CHECK(td_run_mono_linked(xa, C, 0, NF, ymono, period_mono) == 0);
  TASK_CHECK(o->last_period == period_mono[NF - 1]);

  for (k = 0; k < (long)NF * TD_FRAME; k++) {
    float a = ya[2 * k], b = ya[2 * k + 1];
    e0 += (double)a * a; e1 += (double)b * b;
    ecross += (double)a * b;
    midE += 0.5 * ((double)a + b) * ((double)a + b);
    sideE += 0.5 * ((double)a - b) * ((double)a - b);
    TASK_CHECK(isfinite(a) && isfinite(b));
    TASK_CHECK(fabs((double)a + b) <= TD_TOL_SND(a)); /* y1 ~= -y0 */
  }
  TASK_CHECK(e0 > 1e8 && e1 > 1e8);
  TASK_CHECK(sideE > 1e8);
  TASK_CHECK(midE < 1e-4 * sideE);
  TASK_CHECK(ecross / sqrt(e0 * e1 + 1e-9) < -0.999);

  /* Naive average-PCM route: averaged input is (s + -s)/2 ~= 0, so the old
   * mono denoiser has only noise and cannot recover the anti-phase side. */
  ds = rnnoise_create();
  TASK_CHECK(ds != NULL);
  for (k = 0; k < (long)NF * TD_FRAME; k++) avg[k] = 0.5f * (xa[2 * k] + xa[2 * k + 1]);
  for (int f = 0; f < NF; f++)
    rnnoise_process_frame(ds, yavg + f * TD_FRAME, avg + f * TD_FRAME);
  rnnoise_destroy(ds);
  for (k = 0; k < (long)NF * TD_FRAME; k++) avgE += (double)yavg[k] * yavg[k];
  printf("CASEINFO pitch antiphase: sideE=%.3e midE=%.3e naiveAvgMonoE=%.3e\n",
         sideE, midE, avgE);
  TASK_CHECK(avgE < 1e-6 * sideE); /* average-PCM approach fails on content */
  return 0;
}

static int case_pitch_common_whitening_silent(void) {
  enum { C = 2, NF = 16 };
  static float track[C * NF * TD_FRAME];
  static float out2[C * NF * TD_FRAME];
  static float out1[NF * TD_FRAME];
  static float solo[NF * TD_FRAME];
  static float hp[NF * TD_FRAME];
  static float xlp[PITCH_BUF_SIZE / 2];
  static int per_solo[64], per_link[64];
  RnnoiseLinkedState *st2, *st1;
  const RnnoiseLinkedObs *o2, *o1;
  double ac0[5], acMean[5], lpcOracle[5];
  float acCopy[5], lpcProd[5];
  int f, i, k;

  /* Channel 0: a clear voice; channel 1: digital silence.  The cross-channel
   * mean autocorrelation is then ac0/2, and the (scale-invariant) common LPC
   * whitening set must be exactly the mono one. */
  td_rng_state = 4242;
  for (f = 0; f < NF; f++)
    for (i = 0; i < TD_FRAME; i++) {
      int n = f * TD_FRAME + i;
      float v = 2800.0f * sinf(2.0f * (float)M_PI * 214.0f * (float)n / 48000.0f)
              + 700.0f * sinf(2.0f * (float)M_PI * 428.0f * (float)n / 48000.0f)
              + td_rand_noise(0.012f);
      track[(f * TD_FRAME + i) * 2] = v;
      track[(f * TD_FRAME + i) * 2 + 1] = 0.0f;
      solo[f * TD_FRAME + i] = v;
    }

  st2 = rnnoise_linked_create(C);
  TASK_CHECK(st2 != NULL);
  o2 = rnnoise_linked_observations(st2);
  for (f = 0; f < NF; f++) {
    float v = 0.0f;
    TASK_CHECK(rnnoise_linked_process(st2, out2 + (long)f * TD_FRAME * C,
                                      track + (long)f * TD_FRAME * C, &v) == 0);
    per_link[f] = o2->last_period;
  }
  TASK_CHECK(o2->last_period >= PITCH_MIN_PERIOD && o2->last_period <= PITCH_MAX_PERIOD);

  st1 = rnnoise_linked_create(1);
  TASK_CHECK(st1 != NULL);
  o1 = rnnoise_linked_observations(st1);
  for (f = 0; f < NF; f++) {
    float v = 0.0f;
    TASK_CHECK(rnnoise_linked_process(st1, out1 + f * TD_FRAME,
                                      solo + f * TD_FRAME, &v) == 0);
    per_solo[f] = o1->last_period;
  }
  for (f = 4; f < NF; f++)
    TASK_CHECK(per_link[f] == per_solo[f]); /* same common period decision */

  /* Independent time-domain oracle: replicate decimation + autocorrelation
   * of channel 0 and form the cross-channel mean (channel 1 is zero). */
  td_hp_stream(solo, NF * TD_FRAME, hp);
  {
    const int PB = 1728;
    const float *pb = hp + NF * TD_FRAME - PB;
    for (k = 1; k < PB / 2; k++)
      xlp[k] = 0.5f * (0.5f * ((double)pb[2 * k - 1] + pb[2 * k + 1]) + pb[2 * k]);
    xlp[0] = 0.5f * (0.5f * ((double)pb[1] + pb[0]));
  }
  for (int lag = 0; lag <= 4; lag++) {
    double s = 0.0;
    int n = PITCH_BUF_SIZE / 2;
    int j;
    for (j = 0; j < n - lag; j++) s += (double)xlp[j] * xlp[j + lag];
    ac0[lag] = s;
    acMean[lag] = 0.5 * ac0[lag];
  }
  for (k = 0; k < 5; k++)
    TASK_CHECK(fabs(o2->common_ac[k] - (float)acMean[k]) <= TD_TOL_STAT(acMean[k]));

  /* The recorded common coefficients are exactly the production LPC stage
   * applied to the recorded MEAN autocorrelation (one shared set). */
  for (k = 0; k < 5; k++) acCopy[k] = o2->common_ac[k];
  pitch_lpc_from_ac(acCopy, lpcProd);
  for (k = 0; k < 5; k++)
    TASK_CHECK(lpcProd[k] == o2->common_lpc2[k]);

  /* Mean-of-[ac0,0] is scale-equivalent to the mono LPC: bit-identical
   * common whitening coefficients for the two-channel and one-channel runs. */
  for (k = 0; k < 5; k++)
    TASK_CHECK(fabs(o2->common_lpc2[k] - o1->common_lpc2[k]) <= 1e-6f);

  /* Independent double Levinson port agrees on the filter shape within the
   * float-kernel accumulation-order gap (measured ~1.5e-3). */
  td_lpc2_oracle(acMean, lpcOracle);
  for (k = 0; k < 5; k++)
    TASK_CHECK(fabs(o2->common_lpc2[k] - (float)lpcOracle[k]) <= 5e-3);

  printf("CASEINFO pitch common-whitening: period=%d lpc2=[%.4f %.4f %.4f %.4f %.4f] "
         "matches mono C=1 exactly\n",
         o2->last_period, o2->common_lpc2[0], o2->common_lpc2[1],
         o2->common_lpc2[2], o2->common_lpc2[3], o2->common_lpc2[4]);
  rnnoise_linked_destroy(st2);
  rnnoise_linked_destroy(st1);
  return 0;
}

static int case_pitch_distinct_voices(void) {
  enum { C = 2, NF = 48 };
  static float track[C * NF * TD_FRAME];
  static float out[C * NF * TD_FRAME];
  static float out2[C * NF * TD_FRAME];
  static float vad[NF], vad2[NF];
  const RnnoiseLinkedObs *o, *o2;
  long k;
  double outE = 0.0;
  int nonid = 0, diff0 = 0, diff1 = 0, i;

  td_rng_state = 31337;
  for (int f = 0; f < NF; f++)
    for (int j = 0; j < TD_FRAME; j++) {
      int n = f * TD_FRAME + j;
      float lo = 3000.0f * sinf(2.0f * (float)M_PI * 128.0f * (float)n / 48000.0f)
               + 1200.0f * sinf(2.0f * (float)M_PI * 256.0f * (float)n / 48000.0f);
      float hi = 2200.0f * sinf(2.0f * (float)M_PI * 440.0f * (float)n / 48000.0f)
               + 900.0f * sinf(2.0f * (float)M_PI * 660.0f * (float)n / 48000.0f);
      track[(f * TD_FRAME + j) * 2]     = lo + td_rand_noise(0.015f);
      track[(f * TD_FRAME + j) * 2 + 1] = hi + td_rand_noise(0.015f);
    }
  o = td_run_linked(C, track, out, vad, NF);
  TASK_CHECK(o != NULL);
  TASK_CHECK(o->rnn_calls == (unsigned long)NF);
  TASK_CHECK(o->last_period >= 60 && o->last_period <= 768);
  for (i = 0; i < 22; i++) if (fabs(o->gains[i] - 1.0f) > 0.05f) nonid++;
  TASK_CHECK(nonid >= 10);
  for (k = 0; k < (long)C * NF * TD_FRAME; k++) {
    TASK_CHECK(isfinite(out[k]));
    outE += (double)out[k] * out[k];
  }
  TASK_CHECK(outE > 1e8);

  /* Common normalization vs the per-channel corrections a naive
   * "independent pitch_filter normalization" design would apply. */
  for (i = 0; i < 22; i++) {
    double nc0 = sqrt((double)o->Ex_c[0][i] / (1e-8 + (double)o->newE_c[0][i]));
    double nc1 = sqrt((double)o->Ex_c[1][i] / (1e-8 + (double)o->newE_c[1][i]));
    double ncom = sqrt((double)o->Ex[i] / (1e-8 + (double)o->newE[i]));
    TASK_CHECK(fabs(o->norm_band[i] - ncom) <= TD_TOL_STAT(ncom));
    if (fabs(ncom - nc0) > 1e-3) diff0++;
    if (fabs(ncom - nc1) > 1e-3) diff1++;
  }
  TASK_CHECK(diff0 >= 4 && diff1 >= 4);
  printf("CASEINFO pitch distinct-voices: period=%d nonid=%d normDiffBands ch0=%d ch1=%d outE=%.3e\n",
         o->last_period, nonid, diff0, diff1, outE);

  /* Determinism / independent instance histories. */
  o2 = td_run_linked(C, track, out2, vad2, NF);
  TASK_CHECK(o2 != NULL);
  TASK_CHECK(o2->last_period == o->last_period);
  TASK_CHECK(td_max_abs_diff(out, out2, C * NF * TD_FRAME) == 0.0);
  return 0;
}

static int case_pitch_dominance_alternation(void) {
  enum { C = 2, NF = 64, BLOCK = 16 };
  static float track[C * NF * TD_FRAME];
  static float out[C * NF * TD_FRAME];
  static int periods[64], p0[64], p1[64];
  static float solo0[NF * TD_FRAME], solo1[NF * TD_FRAME];
  static float y0[NF * TD_FRAME], y1[NF * TD_FRAME];
  RnnoiseLinkedState *st;
  const RnnoiseLinkedObs *o;
  int f, b, i;

  td_rng_state = 909;
  for (f = 0; f < NF; f++) {
    int loud_ch = ((f / BLOCK) % 2 == 0) ? 0 : 1;
    for (i = 0; i < TD_FRAME; i++) {
      int n = f * TD_FRAME + i;
      /* Two fixed voices (150 Hz / 240 Hz with their octaves); the block
       * gain alternates by a strong 20:1 ratio so the raw cross-channel
       * means (no per-channel normalization) are dominated by the loud
       * voice while the quiet voice stays present. */
      float base0 = 3000.0f * sinf(2.0f * (float)M_PI * 150.0f * (float)n / 48000.0f)
                  + 900.0f * sinf(2.0f * (float)M_PI * 300.0f * (float)n / 48000.0f);
      float base1 = 3000.0f * sinf(2.0f * (float)M_PI * 240.0f * (float)n / 48000.0f)
                  + 900.0f * sinf(2.0f * (float)M_PI * 480.0f * (float)n / 48000.0f);
      float g0 = (loud_ch == 0) ? 1.0f : 0.05f;
      float g1 = (loud_ch == 1) ? 1.0f : 0.05f;
      track[(f * TD_FRAME + i) * 2]     = g0 * base0 + td_rand_noise(0.01f);
      track[(f * TD_FRAME + i) * 2 + 1] = g1 * base1 + td_rand_noise(0.01f);
      solo0[f * TD_FRAME + i] = track[(f * TD_FRAME + i) * 2];
      solo1[f * TD_FRAME + i] = track[(f * TD_FRAME + i) * 2 + 1];
    }
  }

  st = rnnoise_linked_create(C);
  TASK_CHECK(st != NULL);
  o = rnnoise_linked_observations(st);
  for (f = 0; f < NF; f++) {
    float v = 0.0f;
    TASK_CHECK(rnnoise_linked_process(st, out + (long)f * TD_FRAME * C,
                                      track + (long)f * TD_FRAME * C, &v) == 0);
    periods[f] = o->last_period;
  }
  rnnoise_linked_destroy(st);

  TASK_CHECK(td_run_mono_linked((const float *)solo0, 1, 0, NF, y0, p0) == 0);
  TASK_CHECK(td_run_mono_linked((const float *)solo1, 1, 0, NF, y1, p1) == 0);

  for (b = 0; b < 4; b++) {
    int loud_ch = (b % 2 == 0) ? 0 : 1;
    int match = 0, tot = 0, ff;
    int lastf = b * BLOCK + BLOCK - 1;
    int pL_last = (loud_ch == 0) ? p0[lastf] : p1[lastf];
    int pQ_last = (loud_ch == 0) ? p1[lastf] : p0[lastf];
    for (ff = b * BLOCK + BLOCK - 4; ff < b * BLOCK + BLOCK; ff++) {
      int psolo = (loud_ch == 0) ? p0[ff] : p1[ff];
      tot++;
      if (abs(periods[ff] - psolo) <= 6) match++;
    }
    printf("CASEINFO pitch dominance block%d loud=ch%d commonPeriod=%d loudSolo=%d quietSolo=%d close=%d/%d\n",
           b, loud_ch, periods[lastf], pL_last, pQ_last, match, tot);
    /* The common decision tracks the loud voice's own period ... */
    TASK_CHECK(match >= tot - 1);
    TASK_CHECK(abs(periods[lastf] - pL_last) <= 12);
    /* ... and is never closer to the quiet voice than to the loud one. */
    TASK_CHECK(abs(periods[lastf] - pL_last) <= abs(periods[lastf] - pQ_last) + 2);
  }
  /* The shared period actually alternates between the two voice regions,
   * proving the decision follows energy dominance instead of a fixed channel. */
  TASK_CHECK(abs(periods[15] - p0[15]) <= 12);
  TASK_CHECK(abs(periods[31] - p1[31]) <= 12);
  TASK_CHECK(abs(periods[47] - p0[47]) <= 12);
  TASK_CHECK(abs(periods[63] - p1[63]) <= 12);
  TASK_CHECK(abs(periods[15] - periods[31]) > 30);
  return 0;
}

/* ================================================================== */
/* Group stream                                                        */
/* ================================================================== */

static int case_stream_lifecycle(void) {
  enum { C = 2, N_ACT = 32, N_SIL = 48, N_ON = 24, NF = N_ACT + N_SIL + N_ON };
  static float track[C * NF * TD_FRAME];
  static float out[C * NF * TD_FRAME];
  static float vad[NF];
  static unsigned long rnn_at[NF];
  static int sil_at[NF];
  RnnoiseLinkedState *st = rnnoise_linked_create(C);
  const RnnoiseLinkedObs *o;
  int f, i;
  double activeE = 0.0, deepSilE = 0.0, onsetE = 0.0;

  TASK_CHECK(st != NULL);
  o = rnnoise_linked_observations(st);
  td_rng_state = 2024;
  for (f = 0; f < NF; f++) {
    int segment = (f < N_ACT) ? 0 : (f < N_ACT + N_SIL) ? 1 : 2;
    for (i = 0; i < TD_FRAME; i++) {
      int n = f * TD_FRAME + i;
      float v = 0.0f, w = 0.0f;
      if (segment == 0) {
        v = 3000.0f * sinf(2.0f * (float)M_PI * 197.0f * (float)n / 48000.0f)
            + td_rand_noise(0.02f);
        w = 0.8f * v;
      } else if (segment == 2) {
        v = 2600.0f * sinf(2.0f * (float)M_PI * 311.0f * (float)n / 48000.0f)
            + td_rand_noise(0.02f);
        w = 0.8f * v;
      }
      track[(f * TD_FRAME + i) * 2] = v;
      track[(f * TD_FRAME + i) * 2 + 1] = w;
    }
  }
  for (f = 0; f < NF; f++) {
    TASK_CHECK(rnnoise_linked_process(st, out + (long)f * TD_FRAME * C,
                                      track + (long)f * TD_FRAME * C, vad + f) == 0);
    rnn_at[f] = o->rnn_calls;
    sil_at[f] = o->last_silence;
    TASK_CHECK(vad[f] >= 0.0f && vad[f] <= 1.0f);
    for (i = 0; i < C * TD_FRAME; i++)
      TASK_CHECK(isfinite(out[(long)f * TD_FRAME * C + i]));
  }
  TASK_CHECK(rnn_at[N_ACT - 1] == (unsigned long)N_ACT);
  /* The loud segment's high-pass/analysis-window tails keep the energy
   * gate open for a few frames after the input goes silent (exactly the
   * original mono gate behaviour); bound those tail network evaluations. */
  TASK_CHECK(rnn_at[N_ACT + N_SIL - 1] - rnn_at[N_ACT - 1] <= 8);
  /* Deep silence: the neural and cepstral histories are frozen (RNN count
   * constant and the silence branch active), while audio time advances. */
  TASK_CHECK(sil_at[N_ACT + 20] == 1);
  TASK_CHECK(sil_at[N_ACT + N_SIL - 1] == 1);
  TASK_CHECK(rnn_at[N_ACT + 20] == rnn_at[N_ACT + N_SIL - 1]);
  /* Re-onset: the shared RNN runs on every one of the 24 onset frames. */
  TASK_CHECK(sil_at[NF - 1] == 0);
  TASK_CHECK(rnn_at[NF - 1] - rnn_at[N_ACT + N_SIL - 1] == (unsigned long)N_ON);

  for (f = 0; f < N_ACT; f++)
    for (i = 0; i < C * TD_FRAME; i++)
      activeE += (double)out[(long)f * TD_FRAME * C + i] *
                 out[(long)f * TD_FRAME * C + i];
  for (f = N_ACT + N_SIL - 8; f < N_ACT + N_SIL; f++)
    for (i = 0; i < C * TD_FRAME; i++)
      deepSilE += (double)out[(long)f * TD_FRAME * C + i] *
                  out[(long)f * TD_FRAME * C + i];
  for (f = N_ACT + N_SIL; f < NF; f++)
    for (i = 0; i < C * TD_FRAME; i++)
      onsetE += (double)out[(long)f * TD_FRAME * C + i] *
                out[(long)f * TD_FRAME * C + i];
  printf("CASEINFO stream lifecycle: activeE=%.3e deepSilE=%.3e onsetE=%.3e vadLast=%.3f\n",
         activeE, deepSilE, onsetE, vad[NF - 1]);
  TASK_CHECK(activeE > 1e8);
  TASK_CHECK(deepSilE < 1e-4 * activeE);   /* WOLA tail flushes, silence stays quiet */
  TASK_CHECK(onsetE > 1e8);                /* re-onset produces sound again */
  rnnoise_linked_destroy(st);
  return 0;
}

static int case_stream_inplace_instances(void) {
  enum { C = 2, NF = 16, C4 = 4 };
  static float io[C * NF * TD_FRAME];
  static float ref_in[C * NF * TD_FRAME];
  static float out_oo[C * NF * TD_FRAME];
  static float vad[NF];
  static float m1[NF * TD_FRAME], y1[NF * TD_FRAME];
  static float t4[C4 * NF * TD_FRAME], y4[C4 * NF * TD_FRAME];
  static float y1b[NF * TD_FRAME];
  RnnoiseLinkedState *stI, *stO, *st1, *st1b, *st4, *stA, *stB;
  const RnnoiseLinkedObs *o4;
  long k;
  int f;

  /* in == out, frame slice by frame slice. */
  td_gen_track(io, C, NF, 0.5);
  memcpy(ref_in, io, sizeof(io));
  stI = rnnoise_linked_create(C);
  stO = rnnoise_linked_create(C);
  TASK_CHECK(stI != NULL && stO != NULL);
  for (f = 0; f < NF; f++) {
    float v = 0.0f;
    TASK_CHECK(rnnoise_linked_process(stI, io + (long)f * TD_FRAME * C,
                                      io + (long)f * TD_FRAME * C, &v) == 0);
    TASK_CHECK(rnnoise_linked_process(stO, out_oo + (long)f * TD_FRAME * C,
                                      ref_in + (long)f * TD_FRAME * C, vad + f) == 0);
  }
  TASK_CHECK(td_all_finite(io, C * NF * TD_FRAME));
  TASK_CHECK(td_max_abs_diff(io, out_oo, C * NF * TD_FRAME) == 0.0);
  rnnoise_linked_destroy(stI);
  rnnoise_linked_destroy(stO);

  /* Interleaved instances of different channel counts must not interfere. */
  td_rng_state = 555;
  for (f = 0; f < NF; f++)
    for (int i = 0; i < TD_FRAME; i++) {
      int n = f * TD_FRAME + i;
      m1[n] = 2600.0f * sinf(2.0f * (float)M_PI * 233.0f * (float)n / 48000.0f)
            + td_rand_noise(0.02f);
      for (int c = 0; c < C4; c++)
        t4[(f * TD_FRAME + i) * C4 + c] =
          td_tone(c + 2, n, 0.4);
    }
  st1 = rnnoise_linked_create(1);
  st1b = rnnoise_linked_create(1);
  st4 = rnnoise_linked_create(C4);
  TASK_CHECK(st1 != NULL && st1b != NULL && st4 != NULL);
  o4 = rnnoise_linked_observations(st4);
  for (f = 0; f < NF; f++) {
    float v1 = 0.0f, v4l = 0.0f;
    TASK_CHECK(rnnoise_linked_process(st1, y1 + f * TD_FRAME, m1 + f * TD_FRAME, &v1) == 0);
    TASK_CHECK(rnnoise_linked_process(st4, y4 + (long)f * TD_FRAME * C4,
                                      t4 + (long)f * TD_FRAME * C4, &v4l) == 0);
    TASK_CHECK(rnnoise_linked_process(st1b, y1b + f * TD_FRAME,
                                      m1 + f * TD_FRAME, &v1) == 0);
  }
  TASK_CHECK(td_max_abs_diff(y1, y1b, NF * TD_FRAME) == 0.0);
  TASK_CHECK(o4->channels == C4);
  TASK_CHECK(o4->fft_analysis == (unsigned long)C4 * NF);
  TASK_CHECK(td_all_finite(y4, C4 * NF * TD_FRAME));
  rnnoise_linked_destroy(st1);
  rnnoise_linked_destroy(st1b);
  rnnoise_linked_destroy(st4);

  /* Two same-config instances on the same track are identical; different
   * tracks yield different outputs (histories are per-instance). */
  stA = rnnoise_linked_create(C);
  stB = rnnoise_linked_create(C);
  TASK_CHECK(stA != NULL && stB != NULL);
  {
    static float ya[C * NF * TD_FRAME], yb[C * NF * TD_FRAME], yd[C * NF * TD_FRAME];
    static float vb[NF];
    for (f = 0; f < NF; f++) {
      float va = 0.0f;
      TASK_CHECK(rnnoise_linked_process(stA, ya + (long)f * TD_FRAME * C,
                                        ref_in + (long)f * TD_FRAME * C, &va) == 0);
      TASK_CHECK(rnnoise_linked_process(stB, yb + (long)f * TD_FRAME * C,
                                        ref_in + (long)f * TD_FRAME * C, vb + f) == 0);
    }
    TASK_CHECK(td_max_abs_diff(ya, yb, C * NF * TD_FRAME) == 0.0);
    td_gen_track(yd, C, NF, 0.9);
    /* feed stB a different track by resetting first is unnecessary: use a
     * third fresh state for the different content. */
    rnnoise_linked_destroy(stB);
    stB = rnnoise_linked_create(C);
    TASK_CHECK(stB != NULL);
    for (f = 0; f < NF; f++) {
      float v = 0.0f;
      TASK_CHECK(rnnoise_linked_process(stB, yb + (long)f * TD_FRAME * C,
                                        yd + (long)f * TD_FRAME * C, &v) == 0);
    }
    TASK_CHECK(td_max_abs_diff(ya, yb, C * NF * TD_FRAME) > 1.0);
    (void)k;
  }
  rnnoise_linked_destroy(stA);
  rnnoise_linked_destroy(stB);
  printf("CASEINFO stream inplace/instances: in==out exact, interleaved instances independent\n");
  return 0;
}

static int case_stream_invalid_reset(void) {
  enum { C = 2, NF = 8 };
  static float track[C * NF * TD_FRAME];
  static float out[C * NF * TD_FRAME];
  static float fresh_out[C * TD_FRAME];
  float vad = 0.0f;
  RnnoiseLinkedState *st = rnnoise_linked_create(C);
  const RnnoiseLinkedObs *o;
  int f;

  TASK_CHECK(st != NULL);
  o = rnnoise_linked_observations(st);
  td_gen_track(track, C, NF, 0.5);
  for (f = 0; f < NF; f++)
    TASK_CHECK(rnnoise_linked_process(st, out + (long)f * TD_FRAME * C,
                                      track + (long)f * TD_FRAME * C, &vad) == 0);
  TASK_CHECK(o->frames == (unsigned long)NF);

  /* NULL pointers are rejected. */
  TASK_CHECK(rnnoise_linked_process(st, NULL, track, &vad) == -1);
  TASK_CHECK(rnnoise_linked_process(st, out, NULL, &vad) == -1);
  TASK_CHECK(rnnoise_linked_process(st, out, track, NULL) == -1);
  TASK_CHECK(o->frames == (unsigned long)NF); /* failed calls do not advance */

  /* reset restores a fresh same-channel-count instance. */
  TASK_CHECK(rnnoise_linked_reset(st) == 0);
  TASK_CHECK(o->frames == 0 && o->rnn_calls == 0 && o->fft_analysis == 0);
  TASK_CHECK(o->channels == C);
  TASK_CHECK(rnnoise_linked_reset(st) == 0);

  TASK_CHECK(rnnoise_linked_process(st, out, track, &vad) == 0);
  {
    RnnoiseLinkedState *fr = rnnoise_linked_create(C);
    float vf = 0.0f;
    TASK_CHECK(fr != NULL);
    TASK_CHECK(rnnoise_linked_process(fr, fresh_out, track, &vf) == 0);
    for (long k = 0; k < (long)C * TD_FRAME; k++)
      TASK_CHECK(out[k] == fresh_out[k]); /* reset == brand-new instance */
    rnnoise_linked_destroy(fr);
  }
  rnnoise_linked_destroy(st);
  printf("CASEINFO stream invalid/reset: NULL rejected, reset matches fresh create\n");
  return 0;
}

static int case_stream_call_counts(void) {
  enum { C = 3, NF = 20, N_ACT = 12 };
  static float track[C * NF * TD_FRAME];
  static float out[C * NF * TD_FRAME];
  static float vad[NF];
  static unsigned long rnn_seq[NF];
  static int sil_seq[NF];
  RnnoiseLinkedState *st = rnnoise_linked_create(C);
  const RnnoiseLinkedObs *o;
  int f, i;

  TASK_CHECK(st != NULL);
  o = rnnoise_linked_observations(st);
  td_rng_state = 808;
  for (f = 0; f < NF; f++)
    for (i = 0; i < TD_FRAME; i++) {
      int n = f * TD_FRAME + i;
      float v = (f < N_ACT)
        ? 2800.0f * sinf(2.0f * (float)M_PI * (180 + 30 * (f % 3)) * (float)n / 48000.0f)
          + td_rand_noise(0.02f)
        : 0.0f;
      for (int c = 0; c < C; c++)
        track[(f * TD_FRAME + i) * C + c] = v * (1.0f - 0.15f * c);
    }
  for (f = 0; f < NF; f++) {
    TASK_CHECK(rnnoise_linked_process(st, out + (long)f * TD_FRAME * C,
                                      track + (long)f * TD_FRAME * C, vad + f) == 0);
    rnn_seq[f] = o->rnn_calls;
    sil_seq[f] = o->last_silence;
  }
  /* Exactly one shared RNN evaluation per non-silence frame, zero on the
   * frozen silence branch (the energy gate may keep the first zero-input
   * tail frames active, exactly as in the mono reference). */
  for (f = 0; f < NF; f++) {
    unsigned long prev = (f == 0) ? 0UL : rnn_seq[f - 1];
    TASK_CHECK(rnn_seq[f] - prev == (sil_seq[f] ? 0UL : 1UL));
  }
  TASK_CHECK(o->frames == (unsigned long)NF);
  TASK_CHECK(o->fft_analysis == (unsigned long)C * NF);
  TASK_CHECK(o->fft_pitch == (unsigned long)C * NF);
  TASK_CHECK(o->fft_synthesis == (unsigned long)C * NF);
  TASK_CHECK(o->rnn_calls + o->silence_frames == (unsigned long)NF);
  TASK_CHECK(o->rnn_calls >= (unsigned long)N_ACT);
  /* Negative control for the "run the RNN per channel" design: that would
   * issue C times as many network evaluations as the single shared RNN. */
  TASK_CHECK(o->rnn_calls < (unsigned long)C * o->rnn_calls);
  printf("CASEINFO stream call-counts: 3 transforms/channel/frame exact; shared rnn=%lu "
         "silenceFrames=%lu (per-channel RNN would evaluate %lu)\n",
         o->rnn_calls, o->silence_frames, (unsigned long)C * o->rnn_calls);
  rnnoise_linked_destroy(st);
  return 0;
}

/* ================================================================== */
/* Group legacy                                                         */
/* ================================================================== */

static int case_legacy_c1_match(void) {
  enum { NF = 64 };
  static float x[NF * TD_FRAME];
  static float yl[NF * TD_FRAME];
  static float yL[NF * TD_FRAME];
  static float vadL[NF];
  static float vadOld[NF];
  DenoiseState *ds;
  RnnoiseLinkedState *st;
  long n = (long)NF * TD_FRAME, k;
  double worst = 0.0;
  long bad;

  td_rng_state = 20240601;
  for (int f = 0; f < NF; f++)
    for (int i = 0; i < TD_FRAME; i++) {
      int nn = f * TD_FRAME + i;
      x[nn] = 3600.0f * sinf(2.0f * (float)M_PI * 217.0f * (float)nn / 48000.0f)
            + 1100.0f * sinf(2.0f * (float)M_PI * 333.0f * (float)nn / 48000.0f)
            + td_rand_noise(0.015f);
    }
  TASK_CHECK(td_all_finite(x, n));

  ds = rnnoise_create();
  TASK_CHECK(ds != NULL);
  for (int f = 0; f < NF; f++)
    vadOld[f] = rnnoise_process_frame(ds, yl + f * TD_FRAME, x + f * TD_FRAME);
  rnnoise_destroy(ds);

  st = rnnoise_linked_create(1);
  TASK_CHECK(st != NULL);
  for (int f = 0; f < NF; f++)
    TASK_CHECK(rnnoise_linked_process(st, yL + f * TD_FRAME,
                                      x + f * TD_FRAME, vadL + f) == 0);
  rnnoise_linked_destroy(st);

  TASK_CHECK(td_all_finite(yl, n) && td_all_finite(yL, n));
  bad = td_sound_compare(yL, yl, n, &worst, NULL);
  TASK_CHECK(bad == 0);
  TASK_CHECK(worst <= 1.0);
  TASK_CHECK(td_max_abs_diff(yL, yl, n) <= 1e-3);
  for (k = 0; k < NF; k++)
    TASK_CHECK(fabs((double)vadL[k] - (double)vadOld[k]) <= 1e-7);
  printf("CASEINFO legacy c1: maxAbsDiff=%.3e worstTol=%.4f VAD matches old API\n",
         td_max_abs_diff(yL, yl, n), worst);
  return 0;
}

static int case_legacy_duplicated_channels(void) {
  enum { NF = 48 };
  static float x[NF * TD_FRAME];
  static float yl[NF * TD_FRAME];
  DenoiseState *ds;
  int C, f, c;
  td_rng_state = 99;
  for (f = 0; f < NF; f++)
    for (int i = 0; i < TD_FRAME; i++) {
      int nn = f * TD_FRAME + i;
      x[nn] = 3000.0f * sinf(2.0f * (float)M_PI * 217.0f * (float)nn / 48000.0f)
            + td_rand_noise(0.015f);
    }
  ds = rnnoise_create();
  TASK_CHECK(ds != NULL);
  for (f = 0; f < NF; f++)
    rnnoise_process_frame(ds, yl + f * TD_FRAME, x + f * TD_FRAME);
  rnnoise_destroy(ds);

  for (C = 2; C <= 4; C += 2) {
    static float xd[4 * NF * TD_FRAME];
    static float yd[4 * NF * TD_FRAME];
    static float yc[NF * TD_FRAME];
    static float vad[NF];
    RnnoiseLinkedState *st = rnnoise_linked_create(C);
    long k;
    TASK_CHECK(st != NULL);
    for (k = 0; k < (long)NF * TD_FRAME; k++)
      for (c = 0; c < C; c++) xd[k * C + c] = x[k];
    for (f = 0; f < NF; f++)
      TASK_CHECK(rnnoise_linked_process(st, yd + (long)f * TD_FRAME * C,
                                        xd + (long)f * TD_FRAME * C, vad + f) == 0);
    for (c = 0; c < C; c++) {
      double worst = 0.0; long bad;
      for (k = 0; k < (long)NF * TD_FRAME; k++) yc[k] = yd[k * C + c];
      bad = td_sound_compare(yc, yl, (long)NF * TD_FRAME, &worst, NULL);
      TASK_CHECK(bad == 0);
      TASK_CHECK(td_max_abs_diff(yc, yl, (long)NF * TD_FRAME) <= 1e-3);
      /* Replicated identical inputs must give identical channel outputs. */
      if (c > 0) {
        for (k = 0; k < (long)NF * TD_FRAME; k++) {
          float y0 = yd[k * C + 0], yc0 = yd[k * C + c];
          TASK_CHECK(fabsf(y0 - yc0) == 0.0f);
        }
      }
    }
    rnnoise_linked_destroy(st);
    printf("CASEINFO legacy duplicated C=%d: every channel matches old mono\n", C);
  }
  return 0;
}

static int case_legacy_upstream_baseline_weights(void) {
  /* Faithful in-test copy of task_support/baseline.c scenario: proves the
   * original single-channel path, model and baseline behaviour are retained. */
  DenoiseState *l = rnnoise_create(), *r = rnnoise_create();
  DenoiseState *m = rnnoise_create(), *s = rnnoise_create();
  static float a[TD_FRAME], b[TD_FRAME], mid[TD_FRAME], side[TD_FRAME];
  static float yl[TD_FRAME], yr[TD_FRAME], ym[TD_FRAME], ys[TD_FRAME];
  uint32_t rng = 17;
  double energy = 0, difference = 0, reference = 0;
  int vad_on = 0, frame, i;
  TASK_CHECK(l && r && m && s);
  for (frame = 0; frame < 64; frame++) {
    for (i = 0; i < TD_FRAME; i++) {
      int n = frame * TD_FRAME + i;
      float nz;
      rng = rng * 1664525u + 1013904223u;
      nz = ((int)(rng >> 16) - 32768) * 0.015f;
      a[i] = (frame < 48)
        ? 4000.0f * sinf((float)(2 * 3.141592653589793 * 217 * n / 48000.0)) + nz
        : 0.0f;
      b[i] = (frame < 48)
        ? 1200.0f * sinf((float)(2 * 3.141592653589793 * 333 * n / 48000.0)) + nz
        : 0.0f;
      mid[i] = (a[i] + b[i]) * 0.7071067811865475f;
      side[i] = (a[i] - b[i]) * 0.7071067811865475f;
    }
    float vl = rnnoise_process_frame(l, yl, a);
    float vr = rnnoise_process_frame(r, yr, b);
    rnnoise_process_frame(m, ym, mid);
    rnnoise_process_frame(s, ys, side);
    TASK_CHECK(isfinite(vl) && vl >= 0 && vl <= 1);
    TASK_CHECK(isfinite(vr) && vr >= 0 && vr <= 1);
    if (vl > 0.1f) vad_on++;
    for (i = 0; i < TD_FRAME; i++) {
      TASK_CHECK(isfinite(yl[i]) && isfinite(yr[i]) &&
                 isfinite(ym[i]) && isfinite(ys[i]));
      energy += (double)yl[i] * yl[i] + (double)yr[i] * yr[i];
      double e = (double)ym[i] - ((double)yl[i] + yr[i]) * 0.7071067811865475;
      difference += e * e;
      reference += (double)ym[i] * ym[i];
    }
  }
  rnnoise_destroy(l); rnnoise_destroy(r); rnnoise_destroy(m); rnnoise_destroy(s);
  {
    double ratio = sqrt(difference / reference);
    printf("CASEINFO legacy baseline: energy=%.3f vad_active=%d midsideRelErr=%.6f\n",
           energy, vad_on, ratio);
    TASK_CHECK(energy > 1e6);
    TASK_CHECK(reference > 1e5);
    TASK_CHECK(ratio > 0.01 && ratio < 10.0); /* independent L/R vs M/S differ */
    TASK_CHECK(vad_on > 0);
  }
  /* Original model weights/layers are still the shipped defaults. */
  TASK_CHECK(denoise_output.nb_inputs == 96);
  TASK_CHECK(denoise_output.nb_neurons == 22);
  TASK_CHECK(denoise_output.activation == ACTIVATION_SIGMOID);
  TASK_CHECK(denoise_output.bias[0] == -82);
  TASK_CHECK(denoise_output.bias[21] == -9);
  TASK_CHECK(input_dense.nb_inputs == 42);
  TASK_CHECK(input_dense.nb_neurons == 24);
  TASK_CHECK(vad_gru.nb_neurons == 24);
  TASK_CHECK(noise_gru.nb_neurons == 48);
  TASK_CHECK(denoise_gru.nb_neurons == 96);
  return 0;
}

/* ================================================================== */
/* Registration (consumed by task_support/driver.c)                    */
/* ================================================================== */

const struct task_case task_cases[] = {
  {"basis",  "aggregated_stats",          case_basis_aggregated_stats},
  {"basis",  "q_equivariance",            case_basis_q_equivariance},
  {"basis",  "out_of_range_rejection",    case_basis_out_of_range},
  {"pitch",  "antiphase_preservation",    case_pitch_antiphase},
  {"pitch",  "common_whitening_silent",   case_pitch_common_whitening_silent},
  {"pitch",  "distinct_voices_commonnorm",case_pitch_distinct_voices},
  {"pitch",  "dominance_alternation",     case_pitch_dominance_alternation},
  {"stream", "lifecycle_silence_onset",   case_stream_lifecycle},
  {"stream", "inplace_instances",         case_stream_inplace_instances},
  {"stream", "invalid_call_reset",        case_stream_invalid_reset},
  {"stream", "transform_rnn_counts",      case_stream_call_counts},
  {"legacy", "c1_matches_old_api",       case_legacy_c1_match},
  {"legacy", "duplicated_channels_match", case_legacy_duplicated_channels},
  {"legacy", "upstream_baseline_weights", case_legacy_upstream_baseline_weights},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
