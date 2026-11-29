/* Copyright (c) 2024 The RNNoise authors. */
/*
   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions
   are met:

   - Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.

   - Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
   ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
   LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
   A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR
   CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
   EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
   PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
   PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
   LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
   NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
   SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

/* Contract tests for the microphone-array front-end. All reference
   calculations are independent double-precision implementations of the
   high-pass filter, window, 960-point DFT, covariance recurrence, complex
   linear solve and WOLA synthesis. */

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rnnoise.h"
#include "rnnoise_array.h"
#include "task_support/check.h"
#include "task_support/observe.h"

#define NN 480
#define WW 960
#define FREQ 481
#define MAXC 8

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- floating point predicates --------------------------------------- */

static int finite_f(float x) { return isfinite(x); }

static int nearf(float a, float b) {
  if (!isfinite(a) || !isfinite(b)) return 0;
  return fabsf(a - b) <= 3e-4f + 3e-4f*fabsf(b);
}

static int near_pcm(float a, float b) {
  if (!isfinite(a) || !isfinite(b)) return 0;
  return fabsf(a - b) <= 0.02f + 2e-4f*fabsf(b);
}

/* ---- deterministic signal source -------------------------------------- */

static float lcg_f(unsigned int *seed) {
  *seed = *seed*1103515245u + 12345u;
  int v = (int)(*seed >> 16) - 16384;
  return (float)v/16384.0f;
}

static void clamp_range(float *x, int n) {
  int i;
  for (i = 0; i < n; i++) {
    if (!isfinite(x[i])) x[i] = 0.f;
    if (x[i] > 32767.f) x[i] = 32767.f;
    if (x[i] < -32768.f) x[i] = -32768.f;
  }
}

/* ---- independent double-precision reference chain --------------------- */

typedef struct {
  float mem[2];
  float prev[NN];
} RefCh;

/* Float-faithful copy of the production high-pass: float state, double
   intermediates, identical coefficients, so the filter memory evolves
   exactly as in rnnoise_biquad(). */
static void ref_hp(RefCh *ch, const float *in, int stride, float *out) {
  static const float a[2] = {-1.99599f, 0.99600f};
  static const float b[2] = {-2.0f, 1.0f};
  int i;
  for (i = 0; i < NN; i++) {
    float xi = in[i*stride];
    float yi = xi + ch->mem[0];
    ch->mem[0] = ch->mem[1] + (float)(b[0]*(double)xi - a[0]*(double)yi);
    ch->mem[1] = (float)(b[1]*(double)xi - a[1]*(double)yi);
    out[i] = yi;
  }
}

/* Window table computed with the production expression and stored float. */
static float ref_window_table[NN];
static int ref_window_ready = 0;
static void ref_window_init(void) {
  int i;
  if (ref_window_ready) return;
  for (i = 0; i < NN; i++)
    ref_window_table[i] =
      (float)sin(0.5*M_PI*sin(0.5*M_PI*(i + 0.5)/NN)*sin(0.5*M_PI*(i + 0.5)/NN));
  ref_window_ready = 1;
}

static double ref_window(int i) { return (double)ref_window_table[i]; }

static void ref_dft(double out_re[FREQ], double out_im[FREQ], const float *xf) {
  int k, n;
  for (k = 0; k < FREQ; k++) {
    double sr = 0.0, si = 0.0;
    for (n = 0; n < WW; n++) {
      double xv = (double)xf[n];
      double ang = 2.0*M_PI*k*n/WW;
      sr += xv*cos(ang);
      si -= xv*sin(ang);
    }
    /* The production rnn_fft scales the forward transform by 1/960. */
    out_re[k] = sr/WW;
    out_im[k] = si/WW;
  }
}

/* One channel analysis frame: high pass, 960 window, DFT. All production
   float state is reproduced; only the DFT summation uses double. */
static void ref_analyze(RefCh *ch, const float *in, int stride,
                        double xr[FREQ], double xi[FREQ], float hp[NN]) {
  float x[WW];
  int i;
  ref_window_init();
  ref_hp(ch, in, stride, hp);
  for (i = 0; i < NN; i++) {
    x[i] = ch->prev[i];
    x[NN+i] = hp[i];
  }
  for (i = 0; i < NN; i++) {
    float w = ref_window_table[i];
    x[i] *= w;
    x[WW-1-i] *= w;
  }
  memcpy(ch->prev, hp, NN*sizeof(float));
  ref_dft(xr, xi, x);
}

/* Complex Gauss-Jordan solve A q = d, n <= 8, interleaved re/im. */
static int ref_solve(const double *a, const double *rhs, double *q, int n) {
  double m[MAXC*MAXC*2], b[MAXC*2];
  int col, row, i, j, pivot;
  memcpy(m, a, sizeof(double)*2*n*n);
  memcpy(b, rhs, sizeof(double)*2*n);
  for (col = 0; col < n; col++) {
    double best = -1.0;
    pivot = col;
    for (row = col; row < n; row++) {
      double mag = m[2*(row*n+col)]*m[2*(row*n+col)] + m[2*(row*n+col)+1]*m[2*(row*n+col)+1];
      if (mag > best) { best = mag; pivot = row; }
    }
    if (!(best > 0.0)) return -1;
    if (pivot != col) {
      for (j = 0; j < n; j++) {
        double tr = m[2*(col*n+j)], ti = m[2*(col*n+j)+1];
        m[2*(col*n+j)] = m[2*(pivot*n+j)];
        m[2*(col*n+j)+1] = m[2*(pivot*n+j)+1];
        m[2*(pivot*n+j)] = tr;
        m[2*(pivot*n+j)+1] = ti;
      }
      {
        double tr = b[2*col], ti = b[2*col+1];
        b[2*col] = b[2*pivot]; b[2*col+1] = b[2*pivot+1];
        b[2*pivot] = tr; b[2*pivot+1] = ti;
      }
    }
    for (row = 0; row < n; row++) {
      double sr, si, pr, pi, d;
      if (row == col) continue;
      pr = m[2*(col*n+col)]; pi = m[2*(col*n+col)+1];
      d = pr*pr + pi*pi;
      sr = (m[2*(row*n+col)]*pr + m[2*(row*n+col)+1]*pi)/d;
      si = (m[2*(row*n+col)+1]*pr - m[2*(row*n+col)]*pi)/d;
      m[2*(row*n+col)] = m[2*(row*n+col)+1] = 0.0;
      for (j = col+1; j < n; j++) {
        double ar_ = m[2*(row*n+j)], ai = m[2*(row*n+j)+1];
        double br_ = m[2*(col*n+j)], bi = m[2*(col*n+j)+1];
        m[2*(row*n+j)] = ar_ - (sr*br_ - si*bi);
        m[2*(row*n+j)+1] = ai - (sr*bi + si*br_);
      }
      {
        double ar_ = b[2*row], ai = b[2*row+1];
        double br_ = b[2*col], bi = b[2*col+1];
        b[2*row] = ar_ - (sr*br_ - si*bi);
        b[2*row+1] = ai - (sr*bi + si*br_);
      }
    }
  }
  for (i = 0; i < n; i++) {
    double pr = m[2*(i*n+i)], pi = m[2*(i*n+i)+1];
    double d = pr*pr + pi*pi;
    q[2*i] = (b[2*i]*pr + b[2*i+1]*pi)/d;
    q[2*i+1] = (b[2*i+1]*pr - b[2*i]*pi)/d;
  }
  return 0;
}

static void ref_steering(int k, int C, const float *delays, double d[2*MAXC]) {
  int c;
  for (c = 0; c < C; c++) {
    double ang = -2.0*M_PI*k*(double)delays[c]/WW;
    d[2*c] = (k == 0) ? 1.0 : cos(ang);
    d[2*c+1] = (k == 0) ? 0.0 : sin(ang);
  }
}

static void ref_weights(int k, int C, const float *delays, float alpha, float loading,
                        const double *R, double w[2*MAXC]) {
  double a[MAXC*MAXC*2], d[2*MAXC], q[2*MAXC];
  double trace = 0.0, load, dr = 0.0, di = 0.0, d2;
  int r, c;
  (void)alpha;
  for (c = 0; c < C; c++) trace += R[2*(c*C+c)];
  load = (double)loading*(trace/C + 1.0);
  for (r = 0; r < C; r++)
    for (c = 0; c < C; c++) {
      a[2*(r*C+c)] = R[2*(r*C+c)] + (r == c ? load : 0.0);
      a[2*(r*C+c)+1] = R[2*(r*C+c)+1];
    }
  ref_steering(k, C, delays, d);
  ref_solve(a, d, q, C);
  for (c = 0; c < C; c++) {
    dr += d[2*c]*q[2*c] + d[2*c+1]*q[2*c+1];
    di += d[2*c]*q[2*c+1] - d[2*c+1]*q[2*c];
  }
  d2 = dr*dr + di*di;
  for (c = 0; c < C; c++) {
    w[2*c] = (q[2*c]*dr + q[2*c+1]*di)/d2;
    w[2*c+1] = (q[2*c+1]*dr - q[2*c]*di)/d2;
  }
  if (k == 0) for (c = 0; c < C; c++) w[2*c+1] = 0.0;
}

/* WOLA inverse, mirroring inverse_transform + frame_synthesis. Inputs are
   forward-DFT spectra scaled by 1/960 (as the production FFT emits them);
   the inverse DFT divides by 960 again and inverse_transform multiplies by
   960, so the time signal is recovered without a net scale. */
static void ref_synthesize(double syn[NN], const double Yr[FREQ], const double Yi[FREQ],
                           float *out) {
  double x[WW], w;
  int n, i;
  for (n = 0; n < WW; n++) {
    double sum = Yr[0];
    for (i = 1; i < NN; i++) {
      double ang = 2.0*M_PI*i*n/WW;
      sum += 2.0*(Yr[i]*cos(ang) - Yi[i]*sin(ang));
    }
    sum += Yr[NN]*cos(M_PI*n);
    x[n] = sum;
  }
  for (i = 0; i < NN; i++) {
    w = ref_window(i);
    x[i] *= w;
    x[WW-1-i] *= w;
  }
  for (i = 0; i < NN; i++) {
    out[i] = (float)(x[i] + syn[i]);
    syn[i] = x[NN+i];
  }
}

/* ====================================================================== */
/* covariance group                                                       */
/* ====================================================================== */

/* Multi-channel scene: coherent plane waves shared by every channel plus a
   substantial independent component per channel. The shared waves make the
   cross-spectra large and well-conditioned for the float/double comparison;
   the independent components make the per-bin covariance full rank so the
   loaded solve stays numerically well conditioned. */
static void make_3mic_scene(float *buf, int frames, int C, unsigned int seed0, float scale) {
  static const double freqs[4] = {0.011, 0.027, 0.043, 0.061};
  static const double amps[4] = {120.0, 85.0, 60.0, 40.0};
  unsigned int seed = seed0 + 1u;
  int f, n, c, j;
  for (f = 0; f < frames; f++)
    for (n = 0; n < NN; n++) {
      long t = (long)f*NN + n;
      for (c = 0; c < C; c++) {
        double v = 0.0;
        for (j = 0; j < 4; j++)
          v += amps[j]*sin(2.0*M_PI*freqs[j]*t + (0.9*j + 0.35)*c);
        v += 55.0*lcg_f(&seed);
        buf[((size_t)f*NN + n)*C + c] = (float)(scale*v);
      }
    }
  clamp_range(buf, frames*NN*C);
}

static int case_cov_update(void) {
  const int C = 3, FR = 5;
  const float delays[3] = {0.f, 1.5f, -2.25f};
  const float alpha = 0.2f, loading = 0.05f;
  float *buf = (float *)malloc((size_t)FR*NN*C*sizeof(float));
  double R[FREQ-1][MAXC][MAXC][2];
  RefCh rc[MAXC];
  DenoiseState *st = rnnoise_create(NULL);
  int f, k, r, c;
  TASK_CHECK(st != NULL && buf != NULL);
  TASK_CHECK(rnnoise_array_configure(st, C, delays, alpha, loading, 0) == 0);
  make_3mic_scene(buf, FR, C, 42, 1.0f);
  memset(R, 0, sizeof(R));
  memset(rc, 0, sizeof(rc));
  for (f = 0; f < FR; f++) {
    double Xre[MAXC][FREQ], Xim[MAXC][FREQ];
    float hp[MAXC][NN];
    for (c = 0; c < C; c++)
      ref_analyze(&rc[c], buf + (size_t)f*NN*C + c, C, Xre[c], Xim[c], hp[c]);
    for (k = 0; k < FREQ-1; k++)
      for (r = 0; r < C; r++)
        for (c = 0; c < C; c++) {
          double vr = Xre[r][k]*Xre[c][k] + Xim[r][k]*Xim[c][k];
          double vi = Xim[r][k]*Xre[c][k] - Xre[r][k]*Xim[c][k];
          R[k][r][c][0] = (1.0-alpha)*R[k][r][c][0] + alpha*vr;
          R[k][r][c][1] = (1.0-alpha)*R[k][r][c][1] + alpha*vi;
        }
    for (k = 0; k < FREQ-1; k++) for (r = 0; r < C; r++) R[k][r][r][1] = 0.0;
    TASK_CHECK(rnnoise_process_array_frame(st, (float[NN]){0},
                buf + (size_t)f*NN*C, 1) >= 0.f);
  }
  /* Every stored element is finite and the matrix is Hermitian; the strict
     float/double numeric comparison is applied to energy-significant bins
     (near-null bins hold only roundoff and have no meaningful exact value). */
  {
    int saw_imag = 0, hermitian = 1, bin_ok = 1, significant = 0;
    for (k = 0; k < FREQ-1; k++) {
      float rr[9], ri[9], wr[3], wi[3];
      int is_sig = k >= 2 &&
        (R[k][0][0][0] > 5.0 || R[k][1][1][0] > 5.0 || R[k][2][2][0] > 5.0);
      TASK_CHECK(rnnoise_array_get_bin(st, k, rr, ri, wr, wi) == 0);
      for (r = 0; r < C; r++) for (c = 0; c < C; c++) {
        TASK_CHECK(finite_f(rr[r*C+c]) && finite_f(ri[r*C+c]));
        if (fabsf(ri[r*C+c]) > 1.f) saw_imag = 1;
        if (fabsf(rr[r*C+c] - rr[c*C+r]) > 1e-4f + 1e-5f*fabsf(rr[r*C+c]) ||
            fabsf(ri[r*C+c] + ri[c*C+r]) > 1e-4f + 1e-5f*fabsf(ri[r*C+c]))
          hermitian = 0;
        if (is_sig) {
          significant++;
          if (!nearf(rr[r*C+c], (float)R[k][r][c][0]) ||
              !nearf(ri[r*C+c], (float)R[k][r][c][1])) bin_ok = 0;
        }
      }
    }
    TASK_CHECK(significant >= 12);
    TASK_CHECK(bin_ok);
    TASK_CHECK(saw_imag);
    TASK_CHECK(hermitian);
    /* DC stays real. */
    {
      float rr[9], ri[9], wr[3], wi[3];
      int imag_zero = 1, i;
      TASK_CHECK(rnnoise_array_get_bin(st, 0, rr, ri, wr, wi) == 0);
      for (i = 0; i < 9; i++) if (ri[i] != 0.f) imag_zero = 0;
      for (i = 0; i < 3; i++) if (wi[i] != 0.f) imag_zero = 0;
      TASK_CHECK(imag_zero);
    }
  }
  /* Solver check: feed the exact stored (float) covariance back into the
     independent double solve, so any difference is solver arithmetic only,
     not the separately-validated covariance recurrence. The distortionless
     constraint w^H d = 1 is checked at every bin. */
  {
    int wok = 1, constraint = 1, checked = 0;
    for (k = 0; k < FREQ-1; k++) {
      double Rk[MAXC*MAXC*2], w[2*MAXC], d[2*MAXC];
      float rr[9], ri[9], wr[3], wi[3];
      int is_sig;
      TASK_CHECK(rnnoise_array_get_bin(st, k, rr, ri, wr, wi) == 0);
      for (r = 0; r < C; r++) for (c = 0; c < C; c++) {
        Rk[2*(r*C+c)] = rr[r*C+c]; Rk[2*(r*C+c)+1] = ri[r*C+c];
      }
      /* Gate on the stored float energy so the solver comparison only runs
         where the matrix is well conditioned. */
      is_sig = k >= 2 && (rr[0] > 5.0f || rr[4] > 5.0f || rr[8] > 5.0f);
      ref_weights(k, C, delays, alpha, loading, Rk, w);
      if (is_sig) {
        checked++;
        for (c = 0; c < C; c++)
          if (!nearf(wr[c], (float)w[2*c]) || !nearf(wi[c], (float)w[2*c+1])) wok = 0;
      }
      ref_steering(k, C, delays, d);
      {
        double gr = 0.0, gi = 0.0;
        for (c = 0; c < C; c++) {
          gr += w[2*c]*d[2*c] + w[2*c+1]*d[2*c+1];
          gi += w[2*c]*d[2*c+1] - w[2*c+1]*d[2*c];
        }
        if (fabs(gr - 1.0) > 1e-3 || fabs(gi) > 1e-3) constraint = 0;
      }
    }
    TASK_CHECK(checked >= 12);
    TASK_CHECK(wok);
    TASK_CHECK(constraint);
  }
  free(buf);
  rnnoise_destroy(st);
  return 0;
}

static int case_cov_freeze(void) {
  const int C = 3, FR = 6;
  const float delays[3] = {0.f, 0.75f, -1.25f};
  float *buf = (float *)malloc((size_t)FR*NN*C*sizeof(float));
  DenoiseState *st = rnnoise_create(NULL);
  float snap_re[9], snap_im[9], swr[3], swi[3];
  float rr[9], ri[9], wr[3], wi[3];
  int f;
  TASK_CHECK(st != NULL && buf != NULL);
  TASK_CHECK(rnnoise_array_configure(st, C, delays, 0.3f, 0.02f, 0) == 0);
  make_3mic_scene(buf, FR, C, 7, 1.0f);
  for (f = 0; f < 3; f++)
    TASK_CHECK(rnnoise_process_array_frame(st, (float[NN]){0},
                buf + (size_t)f*NN*C, 1) >= 0.f);
  TASK_CHECK(rnnoise_array_get_bin(st, 37, snap_re, snap_im, swr, swi) == 0);
  TASK_CHECK(snap_re[0] > 0.f);
  /* Frozen frames: analysis and output continue, covariance is untouched. */
  for (f = 3; f < FR; f++) {
    float out[NN];
    float v = rnnoise_process_array_frame(st, out, buf + (size_t)f*NN*C, 0);
    int n;
    TASK_CHECK(v >= 0.f);
    for (n = 0; n < NN; n++) TASK_CHECK(finite_f(out[n]));
  }
  TASK_CHECK(rnnoise_array_get_bin(st, 37, rr, ri, wr, wi) == 0);
  TASK_CHECK(memcmp(rr, snap_re, sizeof(rr)) == 0 && memcmp(ri, snap_im, sizeof(ri)) == 0);
  /* Same steering, frozen R: weights stay the same as well. */
  TASK_CHECK(memcmp(wr, swr, sizeof(wr)) == 0 && memcmp(wi, swi, sizeof(wi)) == 0);
  free(buf);
  rnnoise_destroy(st);
  return 0;
}

static int case_cov_steering(void) {
  const int C = 3, FR = 4;
  const float delays[3] = {0.f, 1.5f, -2.25f};
  const float delays2[3] = {0.f, -3.0f, 4.5f};
  float *buf = (float *)malloc((size_t)FR*NN*C*sizeof(float));
  DenoiseState *st = rnnoise_create(NULL);
  float rre[9], rim[9], wre[3], wim[3], old_wr[3], old_wi[3];
  float snap_re[9], snap_im[9];
  int f;
  TASK_CHECK(st != NULL && buf != NULL);
  TASK_CHECK(rnnoise_array_configure(st, C, delays, 0.25f, 0.03f, 0) == 0);
  make_3mic_scene(buf, FR, C, 99, 1.0f);
  for (f = 0; f < 2; f++)
    TASK_CHECK(rnnoise_process_array_frame(st, (float[NN]){0},
                buf + (size_t)f*NN*C, 1) >= 0.f);
  TASK_CHECK(rnnoise_array_get_bin(st, 41, rre, rim, old_wr, old_wi) == 0);
  memcpy(snap_re, rre, sizeof(rre));
  memcpy(snap_im, rim, sizeof(rim));
  TASK_CHECK(rnnoise_array_set_delays(st, delays2) == 0);
  /* Before the next frame: covariance preserved and weights still old. */
  TASK_CHECK(rnnoise_array_get_bin(st, 41, rre, rim, wre, wim) == 0);
  TASK_CHECK(memcmp(rre, snap_re, sizeof(rre)) == 0);
  TASK_CHECK(memcmp(rim, snap_im, sizeof(rim)) == 0);
  TASK_CHECK(memcmp(wre, old_wr, sizeof(wre)) == 0 && memcmp(wim, old_wi, sizeof(wim)) == 0);
  /* Next frame (frozen) solves against the new steering, R still frozen. */
  TASK_CHECK(rnnoise_process_array_frame(st, (float[NN]){0},
              buf + (size_t)2*NN*C, 0) >= 0.f);
  TASK_CHECK(rnnoise_array_get_bin(st, 41, rre, rim, wre, wim) == 0);
  TASK_CHECK(memcmp(rre, snap_re, sizeof(rre)) == 0);
  TASK_CHECK(memcmp(rim, snap_im, sizeof(rim)) == 0);
  {
    double Rk[MAXC*MAXC*2], w[2*MAXC];
    int c;
    /* Use the exact stored float covariance so only the solver is tested. */
    for (int r2 = 0; r2 < C; r2++) for (c = 0; c < C; c++) {
      Rk[2*(r2*C+c)] = rre[r2*C+c]; Rk[2*(r2*C+c)+1] = rim[r2*C+c];
    }
    ref_weights(41, C, delays2, 0.25f, 0.03f, Rk, w);
    TASK_CHECK(nearf(wre[0], (float)w[0]) && nearf(wim[0], (float)w[1]));
    TASK_CHECK(nearf(wre[1], (float)w[2]) && nearf(wim[1], (float)w[3]));
    TASK_CHECK(nearf(wre[2], (float)w[4]) && nearf(wim[2], (float)w[5]));
  }
  free(buf);
  rnnoise_destroy(st);
  return 0;
}

/* ====================================================================== */
/* render group                                                           */
/* ====================================================================== */

static int case_render_pf0_reference(void) {
  const int C = 3, FR = 8;
  const float delays[3] = {0.f, 1.5f, -2.25f};
  const float alpha = 0.2f, loading = 0.05f;
  float *buf = (float *)malloc((size_t)FR*NN*C*sizeof(float));
  DenoiseState *st = rnnoise_create(NULL);
  RefCh rc[MAXC];
  double syn[NN];
  int f, k;
  TASK_CHECK(st != NULL && buf != NULL);
  TASK_CHECK(rnnoise_array_configure(st, C, delays, alpha, loading, 0) == 0);
  /* Small amplitudes keep the fixed absolute PCM tolerance dominant over
     the float-vs-double DFT summation-order error. */
  make_3mic_scene(buf, FR, C, 1234, 0.15f);
  memset(rc, 0, sizeof(rc));
  memset(syn, 0, sizeof(syn));
  for (f = 0; f < FR; f++) {
    double Xre[MAXC][FREQ], Xim[MAXC][FREQ];
    float hp[MAXC][NN];
    double Yr[FREQ], Yi[FREQ];
    float out[NN], ref[NN];
    int c, n;
    TASK_CHECK(rnnoise_process_array_frame(st, out, buf + (size_t)f*NN*C,
                f % 2 == 0 ? 1 : 0) >= 0.f);
    /* Independent high-pass/window/DFT per channel... */
    for (c = 0; c < C; c++)
      ref_analyze(&rc[c], buf + (size_t)f*NN*C + c, C, Xre[c], Xim[c], hp[c]);
    /* ...mixed with the exact production weights of this frame. This
       isolates the analysis/rendering/WOLA path from the separately tested
       covariance and solver arithmetic. */
    for (k = 0; k < FREQ-1; k++) {
      float rr[9], ri[9], wr[3], wi[3];
      TASK_CHECK(rnnoise_array_get_bin(st, k, rr, ri, wr, wi) == 0);
      Yr[k] = Yi[k] = 0.0;
      for (c = 0; c < C; c++) {
        Yr[k] += (double)wr[c]*Xre[c][k] + (double)wi[c]*Xim[c][k];
        Yi[k] += (double)wr[c]*Xim[c][k] - (double)wi[c]*Xre[c][k];
      }
    }
    /* Nyquist: plain mean of the real per-channel bins. */
    Yr[NN] = Yi[NN] = 0.0;
    for (c = 0; c < C; c++) Yr[NN] += Xre[c][NN];
    Yr[NN] /= C;
    ref_synthesize(syn, Yr, Yi, ref);
    for (n = 0; n < NN; n++) TASK_CHECK(near_pcm(out[n], ref[n]));
  }
  free(buf);
  rnnoise_destroy(st);
  return 0;
}

/* Plane-wave generator: the channel sees s[n - delay_c]. */
static void wave(float *out, int n_total, float delay_c,
                 const float *base, float scale) {
  int n;
  for (n = 0; n < n_total; n++) {
    double pos = (double)n - (double)delay_c;
    int i0 = (int)floor(pos);
    double frac = pos - i0;
    double v0 = (i0 >= 0 && i0 < n_total) ? base[i0] : 0.0;
    double v1 = (i0+1 >= 0 && i0+1 < n_total) ? base[i0+1] : 0.0;
    out[n] = (float)(scale*((1.0-frac)*v0 + frac*v1));
  }
}

static int case_render_interferer(void) {
  const int C = 3;
  const int TRAIN = 24, TEST = 2, FR = TRAIN + TEST;
  const float tar_delays[3] = {0.f, 1.5f, -2.25f};
  const float int_delays[3] = {0.f, -8.0f, 6.5f};
  float *scene = (float *)malloc((size_t)FR*NN*C*sizeof(float));
  float *target = (float *)malloc((size_t)FR*NN*sizeof(float));
  float *interf = (float *)malloc((size_t)FR*NN*sizeof(float));
  DenoiseState *st = rnnoise_create(NULL);
  unsigned int seed = 555;
  int total = FR*NN, f, n, c, k;
  TASK_CHECK(st != NULL && scene != NULL && target != NULL && interf != NULL);
  TASK_CHECK(rnnoise_array_configure(st, C, tar_delays, 0.3f, 1e-4f, 0) == 0);
  for (n = 0; n < total; n++) {
    long t = n;
    target[n] = (float)(120.0*sin(2*M_PI*300*t/48000) + 90.0*sin(2*M_PI*1200*t/48000)
                        + 70.0*sin(2*M_PI*3300*t/48000) + 50.0*sin(2*M_PI*5200*t/48000));
    interf[n] = (float)(160.0*sin(2*M_PI*450*t/48000 + 0.7) + 120.0*sin(2*M_PI*900*t/48000)
                        + 100.0*sin(2*M_PI*2100*t/48000 + 1.3) + 80.0*sin(2*M_PI*4000*t/48000)
                        + 60.0*lcg_f(&seed));
  }
  for (f = 0; f < FR; f++)
    for (c = 0; c < C; c++) {
      float wt[NN], wi[NN];
      wave(wt, NN, tar_delays[c], target + (size_t)f*NN, 1.0f);
      wave(wi, NN, int_delays[c], interf + (size_t)f*NN, 1.0f);
      for (n = 0; n < NN; n++) {
        float v = (f >= TRAIN) ? wt[n] + wi[n] : wi[n];
        scene[((size_t)f*NN + n)*C + c] = v;
      }
    }
  clamp_range(scene, FR*NN*C);
  for (f = 0; f < FR; f++)
    TASK_CHECK(rnnoise_process_array_frame(st, (float[NN]){0},
                scene + (size_t)f*NN*C, f < TRAIN ? 1 : 0) >= 0.f);

  /* Independent spectra of target-only and interferer-only test frames. */
  {
    RefCh rt[MAXC], ri[MAXC];
    double e_mv_i = 0.0, e_eq_i = 0.0, e_mv_t = 0.0, e_eq_t = 0.0;
    int resp_ok = 1;
    memset(rt, 0, sizeof(rt));
    memset(ri, 0, sizeof(ri));
    /* Run the reference channels through the same frame timing (target
       channel is silent during training). */
    for (f = 0; f < FR; f++) {
      double Tre[MAXC][FREQ], Tim[MAXC][FREQ], Ire[MAXC][FREQ], Iim[MAXC][FREQ];
      float hpt[MAXC][NN], hpi[MAXC][NN];
      float tbuf[NN*MAXC], ibuf[NN*C];
      /* Build clean per-source plane waves and run them through the same
         frame timing (the target channel is silent during training). */
      for (c = 0; c < C; c++) {
        float wt[NN], wi2[NN];
        wave(wt, NN, tar_delays[c], target + (size_t)f*NN, 1.0f);
        wave(wi2, NN, int_delays[c], interf + (size_t)f*NN, 1.0f);
        for (n = 0; n < NN; n++) {
          tbuf[n*C + c] = (f >= TRAIN) ? wt[n] : 0.f;
          ibuf[n*C + c] = wi2[n];
        }
        ref_analyze(&rt[c], tbuf + c, C, Tre[c], Tim[c], hpt[c]);
        ref_analyze(&ri[c], ibuf + c, C, Ire[c], Iim[c], hpi[c]);
      }
      if (f != FR-1) continue;
      for (k = 1; k < FREQ-1; k++) {
        float rr[9], ri2[9], wr[3], wi3[3];
        double mvr_i = 0.0, mvi_i = 0.0, eqr_i = 0.0, eqi_i = 0.0;
        double mvr_t = 0.0, mvi_t = 0.0, eqr_t = 0.0, eqi_t = 0.0;
        double d[2*MAXC], gr, gi;
        TASK_CHECK(rnnoise_array_get_bin(st, k, rr, ri2, wr, wi3) == 0);
        for (c = 0; c < C; c++) {
          mvr_i += wr[c]*Ire[c][k] + wi3[c]*Iim[c][k];
          mvi_i += wr[c]*Iim[c][k] - wi3[c]*Ire[c][k];
          eqr_i += Ire[c][k]/C;
          eqi_i += Iim[c][k]/C;
          mvr_t += wr[c]*Tre[c][k] + wi3[c]*Tim[c][k];
          mvi_t += wr[c]*Tim[c][k] - wi3[c]*Tre[c][k];
          eqr_t += Tre[c][k]/C;
          eqi_t += Tim[c][k]/C;
        }
        e_mv_i += mvr_i*mvr_i + mvi_i*mvi_i;
        e_eq_i += eqr_i*eqr_i + eqi_i*eqi_i;
        e_mv_t += mvr_t*mvr_t + mvi_t*mvi_t;
        e_eq_t += eqr_t*eqr_t + eqi_t*eqi_t;
        ref_steering(k, C, tar_delays, d);
        gr = gi = 0.0;
        for (c = 0; c < C; c++) {
          gr += wr[c]*d[2*c] + wi3[c]*d[2*c+1];
          gi += wr[c]*d[2*c+1] - wi3[c]*d[2*c];
        }
        if (fabs(gr - 1.0) > 2e-3 || fabs(gi) > 2e-3) resp_ok = 0;
      }
    }
    TASK_CHECK(e_mv_i > 0.0 && e_eq_i > 0.0);
    TASK_CHECK(10.0*log10(e_eq_i/e_mv_i) >= 6.0);
    TASK_CHECK(resp_ok);
    /* Target direction output is not attenuated versus plain averaging. */
    TASK_CHECK(e_mv_t >= 0.8*e_eq_t);
  }
  free(scene); free(target); free(interf);
  rnnoise_destroy(st);
  return 0;
}

static int case_render_matches_mono(void) {
  const int C = 2, FR = 9;
  const float delays[2] = {0.f, 0.f};
  float *buf = (float *)malloc((size_t)FR*NN*C*sizeof(float));
  float *mono = (float *)malloc((size_t)FR*NN*sizeof(float));
  DenoiseState *arr = rnnoise_create(NULL);
  DenoiseState *ref = rnnoise_create(NULL);
  unsigned int seed = 31337;
  int f, n;
  TASK_CHECK(arr != NULL && ref != NULL && buf != NULL && mono != NULL);
  TASK_CHECK(rnnoise_array_configure(arr, C, delays, 0.2f, 0.01f, 1) == 0);
  for (f = 0; f < FR; f++)
    for (n = 0; n < NN; n++) {
      long t = (long)f*NN + n;
      float v = (f < 2) ? 0.f :
        (float)(1500.0*sin(2*M_PI*220*t/48000) + 700.0*sin(2*M_PI*1700*t/48000)
                + 120.0*lcg_f(&seed));
      mono[f*NN+n] = v;
      buf[((size_t)f*NN+n)*C] = v;
      buf[((size_t)f*NN+n)*C+1] = v;
    }
  clamp_range(buf, FR*NN*C);
  for (f = 0; f < FR; f++) {
    float ao[NN], mo[NN];
    float va = rnnoise_process_array_frame(arr, ao, buf + (size_t)f*NN*C, 1);
    float vm = rnnoise_process_frame(ref, mo, mono + f*NN);
    TASK_CHECK(isfinite(va) && isfinite(vm));
    TASK_CHECK(fabsf(va - vm) <= 3e-4f + 3e-4f*fabsf(vm));
    for (n = 0; n < NN; n++)
      TASK_CHECK(fabsf(ao[n] - mo[n]) <= 0.01f + 1e-4f*fabsf(mo[n]));
    if (f < 2) {
      TASK_CHECK(va == 0.f && vm == 0.f);
      for (n = 0; n < NN; n++) TASK_CHECK(ao[n] == 0.f && mo[n] == 0.f);
    }
  }
  /* Attack recovery: gain ramps rather than opening instantly. */
  {
    float eo = 0.f, el = 0.f;
    /* Re-run a short silence/attack sequence on the equivalent mono path. */
    DenoiseState *s2 = rnnoise_create(NULL);
    float frame[NN], out[NN];
    int j;
    for (j = 0; j < 3; j++) {
      memset(frame, 0, sizeof(frame));
      rnnoise_process_frame(s2, out, frame);
    }
    for (n = 0; n < NN; n++)
      frame[n] = 1500.f*sinf(2.f*(float)M_PI*220*n/48000.f);
    rnnoise_process_frame(s2, out, frame);
    for (n = 0; n < NN; n++) eo += out[n]*out[n];
    for (j = 0; j < 6; j++)
      rnnoise_process_frame(s2, out, frame);
    for (n = 0; n < NN; n++) el += out[n]*out[n];
    TASK_CHECK(eo > 0.f && el > eo);
    rnnoise_destroy(s2);
  }
  free(buf); free(mono);
  rnnoise_destroy(arr); rnnoise_destroy(ref);
  return 0;
}

static int case_render_refmic_silence(void) {
  const int C = 3;
  const float delays[3] = {0.f, 1.0f, -1.0f};
  const float alpha = 0.3f;
  float buf[NN*C];
  DenoiseState *st = rnnoise_create(NULL);
  DenoiseState *quiet = rnnoise_create(NULL);
  float rr[9], ri[9], wr[3], wi[3];
  float out[NN];
  int n, c, f, reached_silence = 0;
  TASK_CHECK(st != NULL && quiet != NULL);
  TASK_CHECK(rnnoise_array_configure(st, C, delays, alpha, 0.02f, 1) == 0);
  TASK_CHECK(rnnoise_array_configure(quiet, C, delays, alpha, 0.02f, 1) == 0);
  for (n = 0; n < NN; n++)
    for (c = 0; c < C; c++) {
      float v = (c == 0) ? 0.f :
        (float)(2000.0*sin(2*M_PI*(500 + 250*c)*(n)/48000.0 + c));
      buf[n*C+c] = v;
    }
  /* Reference mic silent: the other microphones must still update R while
     the silent reference's row and column stay exactly zero. */
  TASK_CHECK(rnnoise_process_array_frame(st, out, buf, 1) >= 0.f);
  TASK_CHECK(rnnoise_array_get_bin(st, 20, rr, ri, wr, wi) == 0);
  TASK_CHECK(rr[4] > 1.f && rr[8] > 1.f);       /* channel 1, 2 diagonals */
  TASK_CHECK(rr[0] == 0.f && ri[0] == 0.f);     /* silent reference */
  for (c = 0; c < C; c++) {
    TASK_CHECK(rr[0*C+c] == 0.f && ri[0*C+c] == 0.f);
    TASK_CHECK(rr[c*C+0] == 0.f && ri[c*C+0] == 0.f);
  }
  /* Zero tail: covariance adaptation is not skipped by the reference mic's
     silence. The 960-sample window keeps prior history for the first two
     frames; once it is fully zero, the EMA strictly decays the diagonals,
     and the original Y-based silence decision eventually triggers. */
  memset(buf, 0, sizeof(buf));
  {
    float d4_start = 0.f, d4_prev = 0.f;
    for (f = 0; f < 8; f++) {
      float d4_now;
      TASK_CHECK(rnnoise_process_array_frame(st, out, buf, 1) >= 0.f);
      TASK_CHECK(rnnoise_array_get_bin(st, 20, rr, ri, wr, wi) == 0);
      d4_now = rr[4];
      TASK_CHECK(rr[0] == 0.f);                   /* reference stays silent */
      if (f == 1) d4_start = d4_now;              /* window now fully zero */
      if (f >= 3) TASK_CHECK(d4_now < d4_prev);   /* strict EMA decay */
      d4_prev = d4_now;
      for (n = 0; n < NN; n++) TASK_CHECK(finite_f(out[n]));
    }
    /* Six pure-zero frames: R *= (1-alpha)^6 with alpha = 0.3. */
    TASK_CHECK(d4_start > 0.f);
    TASK_CHECK(fabsf(d4_prev/d4_start - 0.7f*0.7f*0.7f*0.7f*0.7f*0.7f) < 1e-4f);
  }
  {
    float vad;
    memset(buf, 0, sizeof(buf));
    vad = rnnoise_process_array_frame(st, out, buf, 0);
    TASK_CHECK(vad == 0.f);
    reached_silence = 1;
  }
  TASK_CHECK(reached_silence);
  /* A fresh instance fed only zeros stays fully silent: zero VAD, exact
     zero output (RNN frozen, nothing rendered) and a zero covariance. */
  memset(buf, 0, sizeof(buf));
  for (f = 0; f < 4; f++) {
    TASK_CHECK(rnnoise_process_array_frame(quiet, out, buf, 1) == 0.f);
    for (n = 0; n < NN; n++) TASK_CHECK(out[n] == 0.f);
  }
  TASK_CHECK(rnnoise_array_get_bin(quiet, 20, rr, ri, wr, wi) == 0);
  for (n = 0; n < 9; n++) TASK_CHECK(rr[n] == 0.f && ri[n] == 0.f);
  rnnoise_destroy(st);
  rnnoise_destroy(quiet);
  return 0;
}

/* ====================================================================== */
/* lifecycle group                                                        */
/* ====================================================================== */

static int case_lifecycle_config(void) {
  const float delays[3] = {0.f, 1.5f, -2.25f};
  const float bad_first[3] = {0.5f, 0.f, 0.f};
  const float bad_range[3] = {0.f, 121.f, 0.f};
  const float nan_d[3] = {0.f, NAN, 0.f};
  DenoiseState *st = rnnoise_create(NULL);
  float rr[9], ri[9], wr[3], wi[3];
  TASK_CHECK(st != NULL);
  TASK_CHECK(rnnoise_array_configure(NULL, 2, delays, 0.2f, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 1, delays, 0.2f, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 9, delays, 0.2f, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, NULL, 0.2f, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, bad_first, 0.2f, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, bad_range, 0.2f, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, nan_d, 0.2f, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, delays, 0.0f, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, delays, 1.1f, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, delays, NAN, 0.01f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, delays, 0.2f, 1e-5f, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, delays, 0.2f, INFINITY, 1) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, delays, 0.2f, 0.01f, 2) == -1);
  TASK_CHECK(rnnoise_array_configure(st, 3, delays, 0.2f, 0.01f, 0) == 0);
  /* Reconfiguration allowed before the first processed frame. */
  TASK_CHECK(rnnoise_array_configure(st, 2, (const float[]){0.f, 0.f},
              0.1f, 0.05f, 1) == 0);
  TASK_CHECK(rnnoise_array_get_bin(st, 5, rr, ri, wr, wi) == 0);
  TASK_CHECK(wr[0] == 0.5f && wr[1] == 0.5f && wi[0] == 0.f);
  {
    /* After processing, configuration is rejected and state survives. */
    float frame[NN*2], out[NN];
    int n;
    for (n = 0; n < NN*2; n++) frame[n] = 100.f*sinf(0.05f*n);
    TASK_CHECK(rnnoise_process_array_frame(st, out, frame, 1) >= 0.f);
    TASK_CHECK(rnnoise_array_configure(st, 2, (const float[]){0.f, 0.f},
                0.1f, 0.05f, 1) == -1);
    TASK_CHECK(rnnoise_array_get_bin(st, 5, rr, ri, wr, wi) == 0);
    TASK_CHECK(rr[0] > 0.f);
  }
  rnnoise_destroy(st);
  return 0;
}

static int case_lifecycle_runtime(void) {
  const int C = 4;
  const float delays[4] = {0.f, 0.5f, -0.75f, 1.25f};
  const float bad[4] = {0.f, 0.f, 130.f, 0.f};
  float *buf = (float *)malloc((size_t)3*NN*C*sizeof(float));
  DenoiseState *st = rnnoise_create(NULL);
  DenoiseState *plain = rnnoise_create(NULL);
  float rr[16], ri[16], wr[4], wi[4];
  float out[NN], sentinel[NN];
  unsigned int seed = 808;
  int f, n;
  TASK_CHECK(st != NULL && plain != NULL && buf != NULL);
  TASK_CHECK(rnnoise_array_configure(st, C, delays, 0.25f, 0.02f, 1) == 0);
  for (f = 0; f < 3; f++)
    for (n = 0; n < NN; n++)
      for (int c = 0; c < C; c++)
        buf[((size_t)f*NN+n)*C+c] = 500.f*lcg_f(&seed);
  /* Entry validation: no writes, no advances. */
  for (n = 0; n < NN; n++) sentinel[n] = -12345.0f;
  TASK_CHECK(rnnoise_process_array_frame(plain, out, buf, 1) < 0.f);
  TASK_CHECK(rnnoise_process_array_frame(st, NULL, buf, 1) < 0.f);
  TASK_CHECK(rnnoise_process_array_frame(st, out, NULL, 1) < 0.f);
  TASK_CHECK(rnnoise_process_array_frame(st, out, buf, 2) < 0.f);
  TASK_CHECK(rnnoise_process_array_frame(st, out, buf, -1) < 0.f);
  memcpy(out, sentinel, sizeof(out));
  TASK_CHECK(rnnoise_process_array_frame(st, out, buf, 7) < 0.f);
  TASK_CHECK(memcmp(out, sentinel, sizeof(out)) == 0);
  TASK_CHECK(rnnoise_array_set_delays(plain, delays) == -1);
  TASK_CHECK(rnnoise_array_set_delays(st, NULL) == -1);
  TASK_CHECK(rnnoise_array_set_delays(st, bad) == -1);
  TASK_CHECK(rnnoise_array_get_bin(plain, 0, rr, ri, wr, wi) == -1);
  TASK_CHECK(rnnoise_array_get_bin(st, -1, rr, ri, wr, wi) == -1);
  TASK_CHECK(rnnoise_array_get_bin(st, FREQ-1, rr, ri, wr, wi) == -1);
  TASK_CHECK(rnnoise_array_get_bin(st, 0, NULL, ri, wr, wi) == -1);
  TASK_CHECK(rnnoise_array_get_bin(st, 0, rr, NULL, wr, wi) == -1);
  TASK_CHECK(rnnoise_array_get_bin(st, 0, rr, ri, NULL, wi) == -1);
  TASK_CHECK(rnnoise_array_get_bin(st, 0, rr, ri, wr, NULL) == -1);
  for (n = 0; n < 16; n++) { rr[n] = ri[n] = 777.f; }
  for (n = 0; n < 4; n++) { wr[n] = wi[n] = 777.f; }
  TASK_CHECK(rnnoise_array_get_bin(st, -9, rr, ri, wr, wi) == -1);
  TASK_CHECK(rr[0] == 777.f && wi[3] == 777.f);
  /* Realtime entries do no heap work; every frame is exactly C+2 FFTs. */
  task_heap_begin();
  TASK_CHECK(rnnoise_array_set_delays(st, delays) == 0);
  TASK_CHECK(rnnoise_array_get_bin(st, 11, rr, ri, wr, wi) == 0);
  task_heap_end();
  TASK_CHECK(task_heap_allocations() == 0 && task_heap_frees() == 0);
  for (f = 0; f < 3; f++) {
    task_observe_reset();
    task_heap_begin();
    TASK_CHECK(rnnoise_process_array_frame(st, out, buf + (size_t)f*NN*C,
                f == 0 ? 1 : 0) >= 0.f);
    TASK_CHECK(task_fft_calls() == (unsigned long)(C + 2));
    task_heap_end();
    TASK_CHECK(task_heap_allocations() == 0 && task_heap_frees() == 0);
    for (n = 0; n < NN; n++) TASK_CHECK(finite_f(out[n]));
  }
  rnnoise_destroy(st);
  rnnoise_destroy(plain);
  free(buf);
  return 0;
}

static int case_lifecycle_isolation(void) {
  const float d2[2] = {0.f, 2.0f};
  const float d8[8] = {0.f, 1.f, -1.f, 2.f, -2.f, 3.f, -3.f, 0.5f};
  DenoiseState *a = rnnoise_create(NULL);
  DenoiseState *b = rnnoise_create(NULL);
  DenoiseState *m1 = rnnoise_create(NULL);
  DenoiseState *m2 = rnnoise_create(NULL);
  float *buf2 = (float *)malloc((size_t)4*NN*2*sizeof(float));
  float *buf8 = (float *)malloc((size_t)4*NN*8*sizeof(float));
  float rr[64], ri[64], wr[8], wi[8];
  float out[NN], mono_in[NN], mo1[NN], mo2[NN];
  unsigned int s1 = 11, s2 = 22;
  int f, n;
  TASK_CHECK(a && b && m1 && m2 && buf2 && buf8);
  TASK_CHECK(rnnoise_array_configure(a, 2, d2, 0.2f, 0.02f, 0) == 0);
  TASK_CHECK(rnnoise_array_configure(b, 8, d8, 0.4f, 0.05f, 1) == 0);
  for (f = 0; f < 4; f++)
    for (n = 0; n < NN; n++) {
      int c;
      for (c = 0; c < 2; c++) buf2[((size_t)f*NN+n)*2+c] = 400.f*lcg_f(&s1);
      for (c = 0; c < 8; c++) buf8[((size_t)f*NN+n)*8+c] = 300.f*lcg_f(&s2);
    }
  for (f = 0; f < 4; f++) {
    TASK_CHECK(rnnoise_process_array_frame(a, out, buf2 + (size_t)f*NN*2, 1) >= 0.f);
    TASK_CHECK(rnnoise_process_array_frame(b, out, buf8 + (size_t)f*NN*8, 1) >= 0.f);
  }
  /* Each instance keeps its own channel-sized state. */
  TASK_CHECK(rnnoise_array_get_bin(a, 30, rr, ri, wr, wi) == 0);
  TASK_CHECK(rr[0] > 0.f && rr[3] > 0.f);
  TASK_CHECK(rnnoise_array_get_bin(b, 30, rr, ri, wr, wi) == 0);
  TASK_CHECK(rr[0] > 0.f && rr[63] > 0.f);
  rnnoise_destroy(a);
  /* Destroying one instance leaves the other working and its R intact. */
  TASK_CHECK(rnnoise_array_get_bin(b, 30, rr, ri, wr, wi) == 0);
  TASK_CHECK(rr[63] > 0.f);
  TASK_CHECK(rnnoise_process_array_frame(b, out, buf8, 0) >= 0.f);
  for (n = 0; n < NN; n++) TASK_CHECK(finite_f(out[n]));
  /* The built-in model is shared and unchanged: mono results stay
     deterministic across independently created instances. */
  for (n = 0; n < NN; n++)
    mono_in[n] = 1200.f*sinf(0.031f*n) + 80.f*sinf(0.11f*n);
  TASK_CHECK(rnnoise_process_frame(m1, mo1, mono_in) ==
              rnnoise_process_frame(m2, mo2, mono_in));
  for (n = 0; n < NN; n++) TASK_CHECK(mo1[n] == mo2[n]);
  rnnoise_destroy(b);
  rnnoise_destroy(m1);
  rnnoise_destroy(m2);
  free(buf2);
  free(buf8);
  return 0;
}

const struct task_case task_cases[] = {
  {"covariance", "update_weights", case_cov_update},
  {"covariance", "freeze", case_cov_freeze},
  {"covariance", "steering_switch", case_cov_steering},
  {"render", "pf0_reference_pcm", case_render_pf0_reference},
  {"render", "interferer_suppression", case_render_interferer},
  {"render", "pf1_matches_mono", case_render_matches_mono},
  {"render", "refmic_silence", case_render_refmic_silence},
  {"lifecycle", "configure_validation", case_lifecycle_config},
  {"lifecycle", "runtime_validation", case_lifecycle_runtime},
  {"lifecycle", "instance_isolation", case_lifecycle_isolation},
};

const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
