/* Copyright (c) 2017 Mozilla */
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

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "kiss_fft.h"
#include "common.h"
#include <math.h>
#include "rnnoise.h"
#include "rnnoise_linked.h"
#include "pitch.h"
#include "arch.h"
#include "rnn.h"
#include "rnn_data.h"
#include "celt_lpc.h"
#include "rnnoise_engine.h"

/* Names used by the upstream-shaped frame code. */
#define CEPS_MEM RN_CEPS_MEM
#define NB_DELTA_CEPS RN_NB_DELTA_CEPS
#define NB_FEATURES RN_NB_FEATURES

#define SQUARE(x) ((x)*(x))

#define SMOOTH_BANDS 1

#if SMOOTH_BANDS
#define NB_BANDS 22
#else
#define NB_BANDS 21
#endif

#ifndef TRAINING
#define TRAINING 0
#endif

static const opus_int16 eband5ms[] = {
/*0  200 400 600 800  1k 1.2 1.4 1.6  2k 2.4 2.8 3.2  4k 4.8 5.6 6.8  8k 9.6 12k 15.6 20k*/
  0,  1,  2,  3,  4,  5,  6,  7,  8, 10, 12, 14, 16, 20, 24, 28, 34, 40, 48, 60, 78, 100
};


typedef struct {
  int init;
  kiss_fft_state *kfft;
  float half_window[RN_FRAME_SIZE];
  float dct_table[NB_BANDS*NB_BANDS];
} CommonState;

struct DenoiseState {
  RnChannel ch;   /* the single legacy channel workspace */
  RnShared sh;    /* shared decision state (RNN, cepstral, pitch history) */
};

#if SMOOTH_BANDS
void compute_band_energy(float *bandE, const kiss_fft_cpx *X) {
  int i;
  float sum[NB_BANDS] = {0};
  for (i=0;i<NB_BANDS-1;i++)
  {
    int j;
    int band_size;
    band_size = (eband5ms[i+1]-eband5ms[i])<<RN_FRAME_SIZE_SHIFT;
    for (j=0;j<band_size;j++) {
      float tmp;
      float frac = (float)j/band_size;
      tmp = SQUARE(X[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j].r);
      tmp += SQUARE(X[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j].i);
      sum[i] += (1-frac)*tmp;
      sum[i+1] += frac*tmp;
    }
  }
  sum[0] *= 2;
  sum[NB_BANDS-1] *= 2;
  for (i=0;i<NB_BANDS;i++)
  {
    bandE[i] = sum[i];
  }
}

void compute_band_corr(float *bandE, const kiss_fft_cpx *X, const kiss_fft_cpx *P) {
  int i;
  float sum[NB_BANDS] = {0};
  for (i=0;i<NB_BANDS-1;i++)
  {
    int j;
    int band_size;
    band_size = (eband5ms[i+1]-eband5ms[i])<<RN_FRAME_SIZE_SHIFT;
    for (j=0;j<band_size;j++) {
      float tmp;
      float frac = (float)j/band_size;
      tmp = X[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j].r * P[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j].r;
      tmp += X[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j].i * P[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j].i;
      sum[i] += (1-frac)*tmp;
      sum[i+1] += frac*tmp;
    }
  }
  sum[0] *= 2;
  sum[NB_BANDS-1] *= 2;
  for (i=0;i<NB_BANDS;i++)
  {
    bandE[i] = sum[i];
  }
}

void interp_band_gain(float *g, const float *bandE) {
  int i;
  memset(g, 0, RN_FREQ_SIZE*sizeof(float));
  for (i=0;i<NB_BANDS-1;i++)
  {
    int j;
    int band_size;
    band_size = (eband5ms[i+1]-eband5ms[i])<<RN_FRAME_SIZE_SHIFT;
    for (j=0;j<band_size;j++) {
      float frac = (float)j/band_size;
      g[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j] = (1-frac)*bandE[i] + frac*bandE[i+1];
    }
  }
}
#else
void compute_band_energy(float *bandE, const kiss_fft_cpx *X) {
  int i;
  for (i=0;i<NB_BANDS;i++)
  {
    int j;
    opus_val32 sum = 0;
    for (j=0;j<(eband5ms[i+1]-eband5ms[i])<<RN_FRAME_SIZE_SHIFT;j++) {
      sum += SQUARE(X[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j].r);
      sum += SQUARE(X[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j].i);
    }
    bandE[i] = sum;
  }
}

void interp_band_gain(float *g, const float *bandE) {
  int i;
  memset(g, 0, RN_FREQ_SIZE*sizeof(float));
  for (i=0;i<NB_BANDS;i++)
  {
    int j;
    for (j=0;j<(eband5ms[i+1]-eband5ms[i])<<RN_FRAME_SIZE_SHIFT;j++)
      g[(eband5ms[i]<<RN_FRAME_SIZE_SHIFT) + j] = bandE[i];
  }
}
#endif


CommonState common;

static void check_init() {
  int i;
  if (common.init) return;
  common.kfft = opus_fft_alloc_twiddles(2*RN_FRAME_SIZE, NULL, NULL, NULL, 0);
  for (i=0;i<RN_FRAME_SIZE;i++)
    common.half_window[i] = sin(.5*M_PI*sin(.5*M_PI*(i+.5)/RN_FRAME_SIZE) * sin(.5*M_PI*(i+.5)/RN_FRAME_SIZE));
  for (i=0;i<NB_BANDS;i++) {
    int j;
    for (j=0;j<NB_BANDS;j++) {
      common.dct_table[i*NB_BANDS + j] = cos((i+.5)*j*M_PI/NB_BANDS);
      if (j==0) common.dct_table[i*NB_BANDS + j] *= sqrt(.5);
    }
  }
  common.init = 1;
}

void rn_engine_init_tables(void) {
  check_init();
}

static void dct(float *out, const float *in) {
  int i;
  check_init();
  for (i=0;i<NB_BANDS;i++) {
    int j;
    float sum = 0;
    for (j=0;j<NB_BANDS;j++) {
      sum += in[j] * common.dct_table[j*NB_BANDS + i];
    }
    out[i] = sum*sqrt(2./22);
  }
}

static void forward_transform(kiss_fft_cpx *out, const float *in) {
  int i;
  kiss_fft_cpx x[RN_WINDOW_SIZE];
  kiss_fft_cpx y[RN_WINDOW_SIZE];
  check_init();
  for (i=0;i<RN_WINDOW_SIZE;i++) {
    x[i].r = in[i];
    x[i].i = 0;
  }
  opus_fft(common.kfft, x, y, 0);
  for (i=0;i<RN_FREQ_SIZE;i++) {
    out[i] = y[i];
  }
}

static void inverse_transform(float *out, const kiss_fft_cpx *in) {
  int i;
  kiss_fft_cpx x[RN_WINDOW_SIZE];
  kiss_fft_cpx y[RN_WINDOW_SIZE];
  check_init();
  for (i=0;i<RN_FREQ_SIZE;i++) {
    x[i] = in[i];
  }
  for (;i<RN_WINDOW_SIZE;i++) {
    x[i].r = x[RN_WINDOW_SIZE - i].r;
    x[i].i = -x[RN_WINDOW_SIZE - i].i;
  }
  opus_fft(common.kfft, x, y, 0);
  /* output in reverse order for IFFT. */
  out[0] = RN_WINDOW_SIZE*y[0].r;
  for (i=1;i<RN_WINDOW_SIZE;i++) {
    out[i] = RN_WINDOW_SIZE*y[RN_WINDOW_SIZE - i].r;
  }
}

static void apply_window(float *x) {
  int i;
  check_init();
  for (i=0;i<RN_FRAME_SIZE;i++) {
    x[i] *= common.half_window[i];
    x[RN_WINDOW_SIZE - 1 - i] *= common.half_window[i];
  }
}

int rnnoise_get_size() {
  return sizeof(DenoiseState);
}

int rnnoise_init(DenoiseState *st) {
  memset(st, 0, sizeof(*st));
  return 0;
}

DenoiseState *rnnoise_create() {
  DenoiseState *st;
  st = malloc(rnnoise_get_size());
  if (st == NULL) return NULL;
  rnnoise_init(st);
  rn_engine_init_tables();
  return st;
}

void rnnoise_destroy(DenoiseState *st) {
  free(st);
}

#if TRAINING
int lowpass = RN_FREQ_SIZE;
int band_lp = NB_BANDS;
#endif

static void frame_analysis_channel(RnChannel *st, kiss_fft_cpx *X, float *Ex, const float *in) {
  int i;
  float x[RN_WINDOW_SIZE];
  RNN_COPY(x, st->analysis_mem, RN_FRAME_SIZE);
  for (i=0;i<RN_FRAME_SIZE;i++) x[RN_FRAME_SIZE + i] = in[i];
  RNN_COPY(st->analysis_mem, in, RN_FRAME_SIZE);
  apply_window(x);
  forward_transform(X, x);
#if TRAINING
  for (i=lowpass;i<RN_FREQ_SIZE;i++)
    X[i].r = X[i].i = 0;
#endif
  compute_band_energy(Ex, X);
}

static void frame_synthesis_channel(RnChannel *st, float *out, const kiss_fft_cpx *y) {
  float x[RN_WINDOW_SIZE];
  int i;
  inverse_transform(x, y);
  apply_window(x);
  for (i=0;i<RN_FRAME_SIZE;i++) out[i] = x[i] + st->synthesis_mem[i];
  RNN_COPY(st->synthesis_mem, &x[RN_FRAME_SIZE], RN_FRAME_SIZE);
}

static void biquad(float *y, float mem[2], const float *x, const float *b, const float *a, int N) {
  int i;
  for (i=0;i<N;i++) {
    float xi, yi;
    xi = x[i];
    yi = x[i] + mem[0];
    mem[0] = mem[1] + (b[0]*(double)xi - a[0]*(double)yi);
    mem[1] = (b[1]*(double)xi - a[1]*(double)yi);
    y[i] = yi;
  }
}

/*
 * Common (cross-channel) pitch enhancement and output energy correction.
 * Ex/Ep/Exp are the aggregated band statistics and g the single shared RNN
 * gain vector.  The same interpolated coefficients are applied to every
 * channel spectrum; the enhanced band energies are averaged across
 * channels to form one common normalization.  This is the generalized
 * form of the upstream pitch_filter(); for C==1 every operation is the
 * original single-channel sequence.
 */
static void linked_pitch_filter(kiss_fft_cpx X[][RN_FREQ_SIZE],
                               const kiss_fft_cpx P[][RN_WINDOW_SIZE],
                               int C, const float *Ex, const float *Ep,
                               const float *Exp, const float *g,
                               RnnoiseLinkedObs *obs) {
  int i, c, k;
  float r[NB_BANDS];
  float rf[RN_FREQ_SIZE] = {0};
  for (i=0;i<NB_BANDS;i++) {
    if (Exp[i]>g[i]) r[i] = 1;
    else r[i] = SQUARE(Exp[i])*(1-SQUARE(g[i]))/(.001 + SQUARE(g[i])*(1-SQUARE(Exp[i])));
    r[i] = sqrt(MIN16(1, MAX16(0, r[i])));
    r[i] *= sqrt(Ex[i]/(1e-8+Ep[i]));
  }
  interp_band_gain(rf, r);
  for (c=0;c<C;c++) {
    for (k=0;k<RN_FREQ_SIZE;k++) {
      X[c][k].r += rf[k]*P[c][k].r;
      X[c][k].i += rf[k]*P[c][k].i;
    }
  }
  float newE_c[RN_MAX_CHANNELS][NB_BANDS];
  float newE[NB_BANDS];
  for (c=0;c<C;c++)
    compute_band_energy(newE_c[c], X[c]);
  for (i=0;i<NB_BANDS;i++) {
    newE[i] = 0;
    for (c=0;c<C;c++) newE[i] += newE_c[c][i];
    newE[i] /= C;
  }
  float norm[NB_BANDS];
  float normf[RN_FREQ_SIZE]={0};
  for (i=0;i<NB_BANDS;i++) {
    norm[i] = sqrt(Ex[i]/(1e-8+newE[i]));
  }
  interp_band_gain(normf, norm);
  for (c=0;c<C;c++) {
    for (k=0;k<RN_FREQ_SIZE;k++) {
      X[c][k].r *= normf[k];
      X[c][k].i *= normf[k];
    }
  }
  if (obs != NULL) {
    memcpy(obs->r_band, r, sizeof(r));
    memcpy(obs->rf, rf, sizeof(rf));
    memcpy(obs->newE, newE, sizeof(newE));
    memcpy(obs->norm_band, norm, sizeof(norm));
    memcpy(obs->normf, normf, sizeof(normf));
    memset(obs->newE_c, 0, sizeof(obs->newE_c));
    memcpy(obs->newE_c, newE_c, C*sizeof(newE_c[0]));
  }
}

/*
 * Shared analysis + features for one frame across C channels.  Per-channel
 * analysis spectra and pitch histories are kept in ch[c]; all decisions
 * (common LPC, common period, aggregated statistics, cepstral history and
 * silence gate) live in sh / the aggregated arrays.
 * Returns 1 for the full-silence branch (features zeroed, RNN and pitch
 * filter skipped by the caller; neural/cepstral histories frozen exactly
 * as in the mono reference).
 */
static int engine_compute_features(RnShared *sh, RnChannel *ch, int C,
                                   kiss_fft_cpx X[][RN_FREQ_SIZE],
                                   kiss_fft_cpx P[][RN_WINDOW_SIZE],
                                   float *Ex, float *Ep, float *Cxp,
                                   float *Exp, float *features,
                                   const float hp[][RN_FRAME_SIZE],
                                   RnnoiseLinkedObs *obs) {
  int i, c;
  float E = 0;
  float *ceps_0, *ceps_1, *ceps_2;
  float spec_variability = 0;
  float Ly[NB_BANDS];
  float w[RN_MAX_CHANNELS][PITCH_BUF_SIZE>>1];
  const float *wp[RN_MAX_CHANNELS];
  float ac[5];
  float lpc2[5];
  float Ex_c[RN_MAX_CHANNELS][NB_BANDS];
  float Ep_c[RN_MAX_CHANNELS][NB_BANDS];
  float Cxp_c[RN_MAX_CHANNELS][NB_BANDS];
  int pitch_index;
  float gain;
  float tmp[NB_BANDS];
  float follow, logMax;

  /* Per-channel original analysis transform + band energy. */
  for (c=0;c<C;c++) {
    frame_analysis_channel(&ch[c], X[c], Ex_c[c], hp[c]);
    if (obs != NULL) obs->fft_analysis++;
  }

  /* Each channel advances its own original full-rate pitch history and
   * completes its original downsampling. */
  for (c=0;c<C;c++) {
    RNN_MOVE(ch[c].pitch_buf, &ch[c].pitch_buf[RN_FRAME_SIZE], PITCH_BUF_SIZE-RN_FRAME_SIZE);
    RNN_COPY(&ch[c].pitch_buf[PITCH_BUF_SIZE-RN_FRAME_SIZE], hp[c], RN_FRAME_SIZE);
    pitch_decimate(ch[c].pitch_buf, w[c], PITCH_BUF_SIZE);
    wp[c] = w[c];
  }

  /* One common LPC whitening set from the MEAN of the per-channel
   * autocorrelations; every channel is whitened with that same set. */
  memset(ac, 0, sizeof(ac));
  for (c=0;c<C;c++) {
    float acc[5];
    _celt_autocorr(w[c], acc, NULL, 0, 4, PITCH_BUF_SIZE>>1);
    for (i=0;i<5;i++) ac[i] += acc[i];
  }
  for (i=0;i<5;i++) ac[i] /= C;
  if (obs != NULL) memcpy(obs->common_ac, ac, sizeof(ac)); /* raw mean ac */
  pitch_lpc_from_ac(ac, lpc2);
  if (obs != NULL) memcpy(obs->common_lpc2, lpc2, sizeof(lpc2));
  for (c=0;c<C;c++)
    pitch_whiten(w[c], lpc2, PITCH_BUF_SIZE>>1);

  /* One common period and one shared period/gain history; all pitch
   * inner products/correlations/energies are cross-channel means. */
  gain = rn_pitch_analyze_linked(wp, C, &pitch_index, sh->last_period, sh->last_gain);
  sh->last_period = pitch_index;
  sh->last_gain = gain;
  if (obs != NULL) {
    obs->last_period = pitch_index;
    obs->last_pitch_gain = gain;
  }

  /* Each channel builds its own period spectrum P_c from its own high-pass
   * history at the common period. */
  for (c=0;c<C;c++) {
    float p[RN_WINDOW_SIZE];
    for (i=0;i<RN_WINDOW_SIZE;i++)
      p[i] = ch[c].pitch_buf[PITCH_BUF_SIZE-RN_WINDOW_SIZE-pitch_index+i];
    apply_window(p);
    forward_transform(P[c], p);
    if (obs != NULL) obs->fft_pitch++;
    compute_band_energy(Ep_c[c], P[c]);
    compute_band_corr(Cxp_c[c], X[c], P[c]);
  }

  /* Cross-channel second-order aggregation: mean of the per-channel
   * band energies and of the unnormalized real band correlations. */
  for (i=0;i<NB_BANDS;i++) {
    Ex[i] = Ep[i] = Cxp[i] = 0;
    for (c=0;c<C;c++) {
      Ex[i] += Ex_c[c][i];
      Ep[i] += Ep_c[c][i];
      Cxp[i] += Cxp_c[c][i];
    }
    Ex[i] /= C;
    Ep[i] /= C;
    Cxp[i] /= C;
    Exp[i] = Cxp[i]/sqrt(.001+Ex[i]*Ep[i]);
  }

  dct(tmp, Exp);
  for (i=0;i<NB_DELTA_CEPS;i++) features[NB_BANDS+2*NB_DELTA_CEPS+i] = tmp[i];
  features[NB_BANDS+2*NB_DELTA_CEPS] -= 1.3;
  features[NB_BANDS+2*NB_DELTA_CEPS+1] -= 0.9;
  features[NB_BANDS+3*NB_DELTA_CEPS] = .01*(pitch_index-300);
  logMax = -2;
  follow = -2;
  for (i=0;i<NB_BANDS;i++) {
    Ly[i] = log10(1e-2+Ex[i]);
    Ly[i] = MAX16(logMax-7, MAX16(follow-1.5, Ly[i]));
    logMax = MAX16(logMax, Ly[i]);
    follow = MAX16(follow-1.5, Ly[i]);
    E += Ex[i];
  }
  if (!TRAINING && E < 0.04) {
    /* If there's no audio, avoid messing up the state.  The neural and
     * cepstral histories are frozen; per-channel audio time (HP, analysis
     * memory, pitch buffer, WOLA tail) has already advanced. */
    RNN_CLEAR(features, NB_FEATURES);
    if (obs != NULL) {
      obs->last_silence = 1;
      memcpy(obs->Ex, Ex, sizeof(obs->Ex));
      memcpy(obs->Ep, Ep, sizeof(obs->Ep));
      memcpy(obs->Cxp, Cxp, sizeof(obs->Cxp));
      memcpy(obs->Exp, Exp, sizeof(obs->Exp));
      memcpy(obs->Ex_c, Ex_c, sizeof(obs->Ex_c));
      memcpy(obs->Ep_c, Ep_c, sizeof(obs->Ep_c));
      memcpy(obs->Cxp_c, Cxp_c, sizeof(obs->Cxp_c));
      RNN_CLEAR(obs->features, NB_FEATURES);
    }
    return 1;
  }
  dct(features, Ly);
  features[0] -= 12;
  features[1] -= 4;
  ceps_0 = sh->cepstral_mem[sh->memid];
  ceps_1 = (sh->memid < 1) ? sh->cepstral_mem[CEPS_MEM+sh->memid-1] : sh->cepstral_mem[sh->memid-1];
  ceps_2 = (sh->memid < 2) ? sh->cepstral_mem[CEPS_MEM+sh->memid-2] : sh->cepstral_mem[sh->memid-2];
  for (i=0;i<NB_BANDS;i++) ceps_0[i] = features[i];
  sh->memid++;
  for (i=0;i<NB_DELTA_CEPS;i++) {
    features[i] = ceps_0[i] + ceps_1[i] + ceps_2[i];
    features[NB_BANDS+i] = ceps_0[i] - ceps_2[i];
    features[NB_BANDS+NB_DELTA_CEPS+i] =  ceps_0[i] - 2*ceps_1[i] + ceps_2[i];
  }
  /* Spectral variability features. */
  if (sh->memid == CEPS_MEM) sh->memid = 0;
  for (i=0;i<CEPS_MEM;i++)
  {
    int j;
    float mindist = 1e15f;
    for (j=0;j<CEPS_MEM;j++)
    {
      int k;
      float dist=0;
      for (k=0;k<NB_BANDS;k++)
      {
        float tmp2;
        tmp2 = sh->cepstral_mem[i][k] - sh->cepstral_mem[j][k];
        dist += tmp2*tmp2;
      }
      if (j!=i)
        mindist = MIN32(mindist, dist);
    }
    spec_variability += mindist;
  }
  features[NB_BANDS+3*NB_DELTA_CEPS+1] = spec_variability/CEPS_MEM-2.1;

  if (obs != NULL) {
    obs->last_silence = 0;
    memcpy(obs->Ex, Ex, sizeof(obs->Ex));
    memcpy(obs->Ep, Ep, sizeof(obs->Ep));
    memcpy(obs->Cxp, Cxp, sizeof(obs->Cxp));
    memcpy(obs->Exp, Exp, sizeof(obs->Exp));
    memcpy(obs->Ex_c, Ex_c, sizeof(obs->Ex_c));
    memcpy(obs->Ep_c, Ep_c, sizeof(obs->Ep_c));
    memcpy(obs->Cxp_c, Cxp_c, sizeof(obs->Cxp_c));
    memcpy(obs->features, features, sizeof(obs->features));
  }
  return TRAINING && E < 0.1;
}

float rn_engine_process(RnShared *sh, RnChannel *ch, int C,
                        float *const out[], const float *const in[],
                        RnnoiseLinkedObs *obs) {
  int i, c;
  kiss_fft_cpx X[RN_MAX_CHANNELS][RN_FREQ_SIZE];
  kiss_fft_cpx P[RN_MAX_CHANNELS][RN_WINDOW_SIZE];
  float hp[RN_MAX_CHANNELS][RN_FRAME_SIZE];
  float Ex[NB_BANDS], Ep[NB_BANDS];
  float Cxp[NB_BANDS], Exp[NB_BANDS];
  float features[NB_FEATURES];
  float g[NB_BANDS];
  float gf[RN_FREQ_SIZE]={1};
  float vad_prob = 0;
  int silence;
  static const float a_hp[2] = {-1.99599, 0.99600};
  static const float b_hp[2] = {-2, 1};

  if (obs != NULL) obs->channels = C;
  for (c=0;c<C;c++)
    biquad(hp[c], ch[c].mem_hp_x, in[c], b_hp, a_hp, RN_FRAME_SIZE);

  silence = engine_compute_features(sh, ch, C, X, P, Ex, Ep, Cxp, Exp,
                                    features, hp, obs);
  if (obs != NULL) obs->frames++;

  if (!silence) {
    compute_rnn(&sh->rnn, g, &vad_prob, features);
    if (obs != NULL) {
      obs->rnn_calls++;
      obs->last_vad = vad_prob;
      memcpy(obs->gains, g, sizeof(g));
    }
    linked_pitch_filter(X, P, C, Ex, Ep, Exp, g, obs);
    interp_band_gain(gf, g);
    if (obs != NULL) memcpy(obs->gf, gf, sizeof(gf));
    for (c=0;c<C;c++) {
      for (i=0;i<RN_FREQ_SIZE;i++) {
        X[c][i].r *= gf[i];
        X[c][i].i *= gf[i];
      }
    }
  } else {
    if (obs != NULL) {
      obs->silence_frames++;
      obs->last_vad = 0;
      memset(obs->gains, 0, sizeof(obs->gains));
      memset(obs->gf, 0, sizeof(obs->gf));
      memset(obs->rf, 0, sizeof(obs->rf));
      memset(obs->normf, 0, sizeof(obs->normf));
    }
  }

  for (c=0;c<C;c++) {
    frame_synthesis_channel(&ch[c], out[c], X[c]);
    if (obs != NULL) obs->fft_synthesis++;
  }
  return vad_prob;
}

float rnnoise_process_frame(DenoiseState *st, float *out, const float *in) {
  float *outp[1];
  const float *inp[1];
  outp[0] = out;
  inp[0] = in;
  return rn_engine_process(&st->sh, &st->ch, 1, outp, inp, NULL);
}

#if TRAINING

static float uni_rand() {
  return rand()/(double)RAND_MAX-.5;
}

static void rand_resp(float *a, float *b) {
  a[0] = .75*uni_rand();
  a[1] = .75*uni_rand();
  b[0] = .75*uni_rand();
  b[1] = .75*uni_rand();
}

int main(int argc, char **argv) {
  int i;
  int count=0;
  static const float a_hp[2] = {-1.99599, 0.99600};
  static const float b_hp[2] = {-2, 1};
  float a_noise[2] = {0};
  float b_noise[2] = {0};
  float a_sig[2] = {0};
  float b_sig[2] = {0};
  float mem_hp_x[2]={0};
  float mem_hp_n[2]={0};
  float mem_resp_x[2]={0};
  float mem_resp_n[2]={0};
  float x[RN_FRAME_SIZE];
  float n[RN_FRAME_SIZE];
  float xn[RN_FRAME_SIZE];
  int vad_cnt=0;
  int gain_change_count=0;
  float speech_gain = 1, noise_gain = 1;
  FILE *f1, *f2, *fout;
  DenoiseState *st;
  RnChannel speech_ch;
  RnChannel noise_ch;
  DenoiseState *noisy;
  memset(&speech_ch, 0, sizeof(speech_ch));
  memset(&noise_ch, 0, sizeof(noise_ch));
  st = rnnoise_create();
  noisy = rnnoise_create();
  if (argc!=4) {
    fprintf(stderr, "usage: %s <speech> <noise> <output denoised>\n", argv[0]);
    return 1;
  }
  f1 = fopen(argv[1], "r");
  f2 = fopen(argv[2], "r");
  fout = fopen(argv[3], "w");
  for(i=0;i<150;i++) {
    short tmp[RN_FRAME_SIZE];
    fread(tmp, sizeof(short), RN_FRAME_SIZE, f2);
  }
  while (1) {
    kiss_fft_cpx X[RN_FREQ_SIZE], Y[RN_FREQ_SIZE], N[RN_FREQ_SIZE], P[RN_WINDOW_SIZE];
    float Ex[NB_BANDS], Ey[NB_BANDS], En[NB_BANDS], Ep[NB_BANDS];
    float Exp[NB_BANDS];
    float features[NB_FEATURES];
    float g[NB_BANDS];
    float gf[RN_FREQ_SIZE]={1};
    short tmp[RN_FRAME_SIZE];
    float vad=0;
    float vad_prob;
    float E=0;
    if (count==50000000) break;
    if (++gain_change_count > 2821) {
      speech_gain = pow(10., (-40+(rand()%60))/20.);
      noise_gain = pow(10., (-30+(rand()%50))/20.);
      if (rand()%10==0) noise_gain = 0;
      noise_gain *= speech_gain;
      if (rand()%10==0) speech_gain = 0;
      gain_change_count = 0;
      rand_resp(a_noise, b_noise);
      rand_resp(a_sig, b_sig);
      lowpass = RN_FREQ_SIZE * 3000./24000. * pow(50., rand()/(double)RAND_MAX);
      for (i=0;i<NB_BANDS;i++) {
        if (eband5ms[i]<<RN_FRAME_SIZE_SHIFT > lowpass) {
          band_lp = i;
          break;
        }
      }
    }
    if (speech_gain != 0) {
      fread(tmp, sizeof(short), RN_FRAME_SIZE, f1);
      if (feof(f1)) {
        rewind(f1);
        fread(tmp, sizeof(short), RN_FRAME_SIZE, f1);
      }
      for (i=0;i<RN_FRAME_SIZE;i++) x[i] = speech_gain*tmp[i];
      for (i=0;i<RN_FRAME_SIZE;i++) E += tmp[i]*(float)tmp[i];
    } else {
      for (i=0;i<RN_FRAME_SIZE;i++) x[i] = 0;
      E = 0;
    }
    if (noise_gain!=0) {
      fread(tmp, sizeof(short), RN_FRAME_SIZE, f2);
      if (feof(f2)) {
        rewind(f2);
        fread(tmp, sizeof(short), RN_FRAME_SIZE, f2);
      }
      for (i=0;i<RN_FRAME_SIZE;i++) n[i] = noise_gain*tmp[i];
    } else {
      for (i=0;i<RN_FRAME_SIZE;i++) n[i] = 0;
    }
    biquad(x, mem_hp_x, x, b_hp, a_hp, RN_FRAME_SIZE);
    biquad(x, mem_resp_x, x, b_sig, a_sig, RN_FRAME_SIZE);
    biquad(n, mem_hp_n, n, b_hp, a_hp, RN_FRAME_SIZE);
    biquad(n, mem_resp_n, n, b_noise, a_noise, RN_FRAME_SIZE);
    for (i=0;i<RN_FRAME_SIZE;i++) xn[i] = x[i] + n[i];
    if (E > 1e9f) {
      vad_cnt=0;
    } else if (E > 1e8f) {
      vad_cnt -= 5;
    } else if (E > 1e7f) {
      vad_cnt++;
    } else {
      vad_cnt+=2;
    }
    if (vad_cnt < 0) vad_cnt = 0;
    if (vad_cnt > 15) vad_cnt = 15;

    if (vad_cnt >= 10) vad = 0;
    else if (vad_cnt > 0) vad = 0.5f;
    else vad = 1.f;

    frame_analysis_channel(&speech_ch, Y, Ey, x);
    frame_analysis_channel(&noise_ch, N, En, n);
    {
      float Ln[NB_BANDS];
      for (i=0;i<NB_BANDS;i++) Ln[i] = log10(1e-2+En[i]);
      int silence = engine_compute_features(&noisy->sh, &noisy->ch, 1,
                                             &X, &P, Ex, Ep, Exp, Exp,
                                             features, &xn, NULL);
      (void)silence;
      for (i=0;i<NB_BANDS;i++) {
        g[i] = sqrt((Ey[i]+1e-3)/(Ex[i]+1e-3));
        if (g[i] > 1) g[i] = 1;
        if (silence || i > band_lp) g[i] = -1;
        if (Ey[i] < 5e-2 && Ex[i] < 5e-2) g[i] = -1;
        if (vad==0 && noise_gain==0) g[i] = -1;
      }
      count++;
#if 1
      fwrite(features, sizeof(float), NB_FEATURES, stdout);
      fwrite(g, sizeof(float), NB_BANDS, stdout);
      fwrite(Ln, sizeof(float), NB_BANDS, stdout);
      fwrite(&vad, sizeof(float), 1, stdout);
#endif
#if 0
      compute_rnn(&noisy->sh.rnn, g, &vad_prob, features);
      linked_pitch_filter(&X, &P, 1, Ex, Ep, Exp, g, NULL);
      interp_band_gain(gf, g);
      for (i=0;i<RN_FREQ_SIZE;i++) {
        X[i].r *= gf[i];
        X[i].i *= gf[i];
      }
      frame_synthesis_channel(&noisy->ch, xn, X);

      for (i=0;i<RN_FRAME_SIZE;i++) tmp[i] = xn[i];
      fwrite(tmp, sizeof(short), RN_FRAME_SIZE, fout);
#endif
    }
  }
  fprintf(stderr, "matrix size: %d x %d\n", count, NB_FEATURES + 2*NB_BANDS + 1);
  fclose(f1);
  fclose(f2);
  fclose(fout);
  rnnoise_destroy(st);
  rnnoise_destroy(noisy);
  return 0;
}

#endif
