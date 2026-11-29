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

/* Microphone-array spatial front-end: per-bin sample covariance tracking
   and a minimum-variance (loaded diagonal) beamformer, feeding the same
   feature/RNN/synthesis production path as the mono denoiser. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "rnnoise.h"
#include "rnnoise_array.h"
#include "kiss_fft.h"
#include "common.h"
#include "arch.h"
#include "rnn.h"
#include "rnn_data.h"
#include "denoise_internal.h"

/* The built-in model, used if no file is given as input. */
extern const struct RNNModel rnnoise_model_orig;

#define CPLX_RE(a, i) ((a)[2*(i)])
#define CPLX_IM(a, i) ((a)[2*(i)+1])

struct ArrayState {
  int channels;
  int postfilter;
  float alpha;
  float loading;
  float delays[ARRAY_CHANNELS_MAX];
  /* Per-channel high-pass memory (2 each) and 960-point window history. */
  float *mem_hp;
  float *analysis_mem;
  /* Hermitian covariance matrices, FREQ_SIZE x channels x channels,
     complex interleaved, row major. */
  float *cov;
  /* Most recent completed-frame beamformer weights, FREQ_SIZE x channels,
     complex interleaved. */
  float *weights;
};

static int valid_delays(int channels, const float *delays) {
  int c;
  if (delays == NULL || delays[0] != 0.f) return 0;
  for (c = 0; c < channels; c++) {
    if (!isfinite(delays[c])) return 0;
    if (delays[c] < -ARRAY_MAX_DELAY || delays[c] > ARRAY_MAX_DELAY) return 0;
  }
  return 1;
}

/* Initialize the steering vector and the d/channels weights for every bin,
   including Nyquist (always real there). */
static void init_steering(struct ArrayState *ar) {
  int k, c;
  int C = ar->channels;
  for (k = 0; k < FREQ_SIZE; k++) {
    for (c = 0; c < C; c++) {
      float phase = -2.f*(float)M_PI*k*ar->delays[c]/WINDOW_SIZE;
      float wr, wi;
      if (k == 0 || k == FRAME_SIZE) {
        wr = 1.f;
        wi = 0.f;
      } else {
        wr = cosf(phase);
        wi = sinf(phase);
      }
      CPLX_RE(ar->weights, k*C + c) = wr/C;
      CPLX_IM(ar->weights, k*C + c) = wi/C;
    }
  }
}

static void array_state_destroy(struct ArrayState *ar) {
  if (ar == NULL) return;
  free(ar->mem_hp);
  free(ar->analysis_mem);
  free(ar->cov);
  free(ar->weights);
  free(ar);
}

int rnnoise_array_configure(DenoiseState *st, int channels, const float *delays,
                            float alpha, float loading, int postfilter) {
  struct ArrayState *ar, *old;
  size_t cov_size, weight_size;
  if (st == NULL) return -1;
  /* Only the built-in default model is supported, and configuration has to
     happen before any frame (mono or array) is processed. */
  if (st->rnn.model != &rnnoise_model_orig || st->used) return -1;
  if (channels < ARRAY_CHANNELS_MIN || channels > ARRAY_CHANNELS_MAX) return -1;
  if (!valid_delays(channels, delays)) return -1;
  if (!isfinite(alpha) || alpha < 1e-4f || alpha > 1.f) return -1;
  if (!isfinite(loading) || loading < 1e-4f || loading > 1.f) return -1;
  if (postfilter != 0 && postfilter != 1) return -1;

  cov_size = (size_t)FREQ_SIZE*channels*channels*2*sizeof(float);
  weight_size = (size_t)FREQ_SIZE*channels*2*sizeof(float);
  ar = (struct ArrayState *)calloc(1, sizeof(*ar));
  if (ar == NULL) return -2;
  ar->channels = channels;
  ar->postfilter = postfilter;
  ar->alpha = alpha;
  ar->loading = loading;
  memcpy(ar->delays, delays, channels*sizeof(float));
  ar->mem_hp = (float *)calloc((size_t)2*channels, sizeof(float));
  ar->analysis_mem = (float *)calloc((size_t)FRAME_SIZE*channels, sizeof(float));
  ar->cov = (float *)calloc(cov_size, 1);
  ar->weights = (float *)malloc(weight_size);
  if (ar->mem_hp == NULL || ar->analysis_mem == NULL || ar->cov == NULL || ar->weights == NULL) {
    free(ar->mem_hp);
    free(ar->analysis_mem);
    free(ar->cov);
    free(ar->weights);
    free(ar);
    return -2;
  }
  /* FFT resources (twiddles, window) shared with the mono production path. */
  rnnoise_common_init();
  init_steering(ar);

  /* Swap in only once the whole new state is valid so a failure leaves the
     previous state untouched. */
  old = st->array;
  st->array = ar;
  st->array_dtor = array_state_destroy;
  if (old != NULL) array_state_destroy(old);
  return 0;
}

int rnnoise_array_set_delays(DenoiseState *st, const float *delays) {
  struct ArrayState *ar;
  if (st == NULL) return -1;
  ar = st->array;
  if (ar == NULL || !valid_delays(ar->channels, delays)) return -1;
  memcpy(ar->delays, delays, ar->channels*sizeof(float));
  return 0;
}

int rnnoise_array_get_bin(DenoiseState *st, int bin,
                          float *covariance_re, float *covariance_im,
                          float *weight_re, float *weight_im) {
  struct ArrayState *ar;
  int C, i;
  if (st == NULL) return -1;
  ar = st->array;
  if (ar == NULL || bin < 0 || bin >= FREQ_SIZE - 1) return -1;
  if (covariance_re == NULL || covariance_im == NULL ||
      weight_re == NULL || weight_im == NULL) return -1;
  C = ar->channels;
  for (i = 0; i < C*C; i++) {
    covariance_re[i] = CPLX_RE(ar->cov, ((size_t)bin*C*C + i));
    covariance_im[i] = CPLX_IM(ar->cov, ((size_t)bin*C*C + i));
  }
  for (i = 0; i < C; i++) {
    weight_re[i] = CPLX_RE(ar->weights, ((size_t)bin*C + i));
    weight_im[i] = CPLX_IM(ar->weights, ((size_t)bin*C + i));
  }
  return 0;
}

/* Complex Gauss-Jordan solve A q = d with partial pivoting. a and rhs hold
   interleaved real/imaginary values, n <= ARRAY_CHANNELS_MAX. */
static int complex_solve(const float *a, const float *rhs, float *q, int n) {
  float m[ARRAY_CHANNELS_MAX*ARRAY_CHANNELS_MAX*2];
  float b[ARRAY_CHANNELS_MAX*2];
  int col, row, i, j, pivot;
  memcpy(m, a, sizeof(float)*2*n*n);
  memcpy(b, rhs, sizeof(float)*2*n);
  for (col = 0; col < n; col++) {
    float best = -1.f;
    pivot = col;
    for (row = col; row < n; row++) {
      float mag = CPLX_RE(m, row*n+col)*CPLX_RE(m, row*n+col) +
                  CPLX_IM(m, row*n+col)*CPLX_IM(m, row*n+col);
      if (mag > best) {
        best = mag;
        pivot = row;
      }
    }
    if (!(best > 0.f)) return -1;
    if (pivot != col) {
      for (j = 0; j < n; j++) {
        float tr = CPLX_RE(m, col*n+j);
        float ti = CPLX_IM(m, col*n+j);
        CPLX_RE(m, col*n+j) = CPLX_RE(m, pivot*n+j);
        CPLX_IM(m, col*n+j) = CPLX_IM(m, pivot*n+j);
        CPLX_RE(m, pivot*n+j) = tr;
        CPLX_IM(m, pivot*n+j) = ti;
      }
      {
        float tr = CPLX_RE(b, col), ti = CPLX_IM(b, col);
        CPLX_RE(b, col) = CPLX_RE(b, pivot);
        CPLX_IM(b, col) = CPLX_IM(b, pivot);
        CPLX_RE(b, pivot) = tr;
        CPLX_IM(b, pivot) = ti;
      }
    }
    for (row = 0; row < n; row++) {
      float sr, si, pr, pi, d;
      if (row == col) continue;
      pr = CPLX_RE(m, col*n+col);
      pi = CPLX_IM(m, col*n+col);
      d = pr*pr + pi*pi;
      sr = (CPLX_RE(m, row*n+col)*pr + CPLX_IM(m, row*n+col)*pi)/d;
      si = (CPLX_IM(m, row*n+col)*pr - CPLX_RE(m, row*n+col)*pi)/d;
      CPLX_RE(m, row*n+col) = CPLX_IM(m, row*n+col) = 0.f;
      for (j = col+1; j < n; j++) {
        float ar_ = CPLX_RE(m, row*n+j), ai = CPLX_IM(m, row*n+j);
        float br_ = CPLX_RE(m, col*n+j), bi = CPLX_IM(m, col*n+j);
        CPLX_RE(m, row*n+j) = ar_ - (sr*br_ - si*bi);
        CPLX_IM(m, row*n+j) = ai - (sr*bi + si*br_);
      }
      {
        float ar_ = CPLX_RE(b, row), ai = CPLX_IM(b, row);
        float br_ = CPLX_RE(b, col), bi = CPLX_IM(b, col);
        CPLX_RE(b, row) = ar_ - (sr*br_ - si*bi);
        CPLX_IM(b, row) = ai - (sr*bi + si*br_);
      }
    }
  }
  for (i = 0; i < n; i++) {
    float pr = CPLX_RE(m, i*n+i), pi = CPLX_IM(m, i*n+i);
    float d = pr*pr + pi*pi;
    CPLX_RE(q, i) = (CPLX_RE(b, i)*pr + CPLX_IM(b, i)*pi)/d;
    CPLX_IM(q, i) = (CPLX_IM(b, i)*pr - CPLX_RE(b, i)*pi)/d;
  }
  return 0;
}

/* Compute one bin's steering vector, loaded system and normalized weight. */
static void solve_bin(const struct ArrayState *ar, int k,
                      float *d, float *w_out) {
  int C = ar->channels;
  int r, c;
  float trace = 0.f;
  float a[ARRAY_CHANNELS_MAX*ARRAY_CHANNELS_MAX*2];
  float q[ARRAY_CHANNELS_MAX*2];
  float load, denom_r, denom_i, denom2;
  const float *Rk = ar->cov + (size_t)k*C*C*2;
  for (c = 0; c < C; c++) {
    float phase = -2.f*(float)M_PI*k*ar->delays[c]/WINDOW_SIZE;
    if (k == 0) {
      CPLX_RE(d, c) = 1.f;
      CPLX_IM(d, c) = 0.f;
    } else {
      CPLX_RE(d, c) = cosf(phase);
      CPLX_IM(d, c) = sinf(phase);
    }
    trace += CPLX_RE(Rk, c*C+c);
  }
  load = ar->loading*(trace/C + 1.f);
  for (r = 0; r < C; r++) {
    for (c = 0; c < C; c++) {
      CPLX_RE(a, r*C+c) = CPLX_RE(Rk, r*C+c) + (r == c ? load : 0.f);
      CPLX_IM(a, r*C+c) = CPLX_IM(Rk, r*C+c);
    }
  }
  if (complex_solve(a, d, q, C) != 0) {
    /* Fall back to the delay-only weight if a bin ever gets singular. */
    for (c = 0; c < C; c++) {
      CPLX_RE(w_out, c) = CPLX_RE(d, c)/C;
      CPLX_IM(w_out, c) = CPLX_IM(d, c)/C;
    }
    return;
  }
  /* s = d^H q, then w = q/s so that w^H d = 1. */
  denom_r = denom_i = 0.f;
  for (c = 0; c < C; c++) {
    denom_r += CPLX_RE(d, c)*CPLX_RE(q, c) + CPLX_IM(d, c)*CPLX_IM(q, c);
    denom_i += CPLX_RE(d, c)*CPLX_IM(q, c) - CPLX_IM(d, c)*CPLX_RE(q, c);
  }
  denom2 = denom_r*denom_r + denom_i*denom_i;
  for (c = 0; c < C; c++) {
    float qr = CPLX_RE(q, c), qi = CPLX_IM(q, c);
    CPLX_RE(w_out, c) = (qr*denom_r + qi*denom_i)/denom2;
    CPLX_IM(w_out, c) = (qi*denom_r - qr*denom_i)/denom2;
  }
  if (k == 0) {
    /* DC stays real: the spectrum of a real signal has no imaginary part. */
    for (c = 0; c < C; c++) CPLX_IM(w_out, c) = 0.f;
  }
}

float rnnoise_process_array_frame(DenoiseState *st, float *output,
                                  const float *interleaved, int learn_noise) {
  struct ArrayState *ar;
  int C, k, c, r;
  /* Bounded by ARRAY_CHANNELS_MAX: no heap allocation on the real-time path. */
  kiss_fft_cpx X[ARRAY_CHANNELS_MAX*FREQ_SIZE];
  float hp[ARRAY_CHANNELS_MAX*FRAME_SIZE];
  kiss_fft_cpx Y[FREQ_SIZE];
  kiss_fft_cpx P[WINDOW_SIZE];
  float Ex[NB_BANDS], Ep[NB_BANDS], Exp[NB_BANDS];
  float features[NB_FEATURES];
  float g[NB_BANDS];
  /* interp_band_gain only fills the lowest 400 bins, so the remaining high
     bins must default to unity gain, exactly as in the mono path. */
  float gf[FREQ_SIZE] = {1.f};
  float vad_prob = 0.f;
  int silence;
  if (st == NULL) return -1.f;
  ar = st->array;
  if (ar == NULL || output == NULL || interleaved == NULL) return -1.f;
  if (learn_noise != 0 && learn_noise != 1) return -1.f;
  st->used = 1;
  C = ar->channels;

  /* channels raw analyses: each microphone keeps its own high-pass and
     window history and yields a pre-mixture complex spectrum X_c. */
  for (c = 0; c < C; c++) {
    float band_tmp[NB_BANDS];
    rnnoise_biquad(hp + (size_t)c*FRAME_SIZE, &ar->mem_hp[2*c],
                   interleaved + c, FRAME_SIZE, C);
    rnnoise_frame_analysis_mem(&ar->analysis_mem[(size_t)c*FRAME_SIZE],
                               &X[(size_t)c*FREQ_SIZE], band_tmp,
                               hp + (size_t)c*FRAME_SIZE, 1);
  }

  /* Covariance adaptation (never fed the mixture Y), then this frame's
     weights. */
  if (learn_noise) {
    for (k = 0; k < FREQ_SIZE - 1; k++) {
      float *Rk = ar->cov + (size_t)k*C*C*2;
      float keep = 1.f - ar->alpha;
      for (r = 0; r < C; r++) {
        for (c = 0; c < C; c++) {
          float xr_r = X[(size_t)r*FREQ_SIZE+k].r;
          float xr_i = X[(size_t)r*FREQ_SIZE+k].i;
          float xc_r = X[(size_t)c*FREQ_SIZE+k].r;
          float xc_i = X[(size_t)c*FREQ_SIZE+k].i;
          float vv_r = xr_r*xc_r + xr_i*xc_i;
          float vv_i = xr_i*xc_r - xr_r*xc_i;
          CPLX_RE(Rk, r*C+c) = keep*CPLX_RE(Rk, r*C+c) + ar->alpha*vv_r;
          CPLX_IM(Rk, r*C+c) = keep*CPLX_IM(Rk, r*C+c) + ar->alpha*vv_i;
        }
      }
      if (k == 0) {
        /* A real signal has no DC imaginary part. */
        for (r = 0; r < C; r++)
          for (c = 0; c < C; c++) CPLX_IM(Rk, r*C+c) = 0.f;
      }
    }
  }

  {
    float d[ARRAY_CHANNELS_MAX*2];
    float wframe[ARRAY_CHANNELS_MAX*2];
    for (k = 0; k < FREQ_SIZE - 1; k++) {
      solve_bin(ar, k, d, wframe);
      Y[k].r = 0.f;
      Y[k].i = 0.f;
      for (c = 0; c < C; c++) {
        float wr = CPLX_RE(wframe, c), wi = CPLX_IM(wframe, c);
        float xr = X[(size_t)c*FREQ_SIZE+k].r;
        float xi = X[(size_t)c*FREQ_SIZE+k].i;
        /* Y = w^H X */
        Y[k].r += wr*xr + wi*xi;
        Y[k].i += wr*xi - wi*xr;
      }
      if (k == 0) Y[k].i = 0.f;   /* DC stays exactly real */
      memcpy(ar->weights + (size_t)k*C*2, wframe, sizeof(float)*2*C);
    }
    /* Nyquist: plain mean of the real per-channel bins. */
    Y[FRAME_SIZE].i = 0.f;
    Y[FRAME_SIZE].r = 0.f;
    for (c = 0; c < C; c++) Y[FRAME_SIZE].r += X[(size_t)c*FREQ_SIZE+FRAME_SIZE].r;
    Y[FRAME_SIZE].r /= C;
    for (c = 0; c < C; c++) {
      CPLX_RE(ar->weights, FRAME_SIZE*C+c) = 1.f/C;
      CPLX_IM(ar->weights, FRAME_SIZE*C+c) = 0.f;
    }
  }

  /* Shared feature production path: band energies from the mixture Y,
     pitch search and periodic spectrum from the reference mic 0. */
  rnnoise_compute_band_energy(Ex, Y);
  silence = rnnoise_frame_features_from_spectrum(st, Y, P, Ex, Ep, Exp, features,
                                                 hp, 1);

  if (!silence) {
    compute_rnn(&st->rnn, g, &vad_prob, features);
    if (ar->postfilter) rnnoise_pitch_filter(Y, P, Ex, Ep, Exp, g);
    /* Gain release and lastg advance follow the mono rules even when the
       post-filter is bypassed. */
    for (k = 0; k < NB_BANDS; k++) {
      float release = .6f;
      g[k] = MAX16(g[k], release*st->lastg[k]);
      st->lastg[k] = g[k];
    }
    if (ar->postfilter) {
      rnnoise_interp_band_gain(gf, g);
      for (k = 0; k < FREQ_SIZE; k++) {
        Y[k].r *= gf[k];
        Y[k].i *= gf[k];
      }
    }
  }

  rnnoise_frame_synthesis(st, output, Y);
  return vad_prob;
}
