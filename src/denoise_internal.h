/* Copyright (c) 2018 Gregor Richards
 * Copyright (c) 2017 Mozilla */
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

/* Private internals shared by the mono denoiser (denoise.c) and the
   microphone-array front-end (array.c). Not part of the public API. */

#ifndef DENOISE_INTERNAL_H
#define DENOISE_INTERNAL_H

#include "kiss_fft.h"
#include "rnnoise.h"
#include "rnn_data.h"

#define FRAME_SIZE_SHIFT 2
#define FRAME_SIZE (120<<FRAME_SIZE_SHIFT)
#define WINDOW_SIZE (2*FRAME_SIZE)
#define FREQ_SIZE (FRAME_SIZE + 1)

#define PITCH_MIN_PERIOD 60
#define PITCH_MAX_PERIOD 768
#define PITCH_FRAME_SIZE 960
#define PITCH_BUF_SIZE (PITCH_MAX_PERIOD+PITCH_FRAME_SIZE)

#define NB_BANDS 22

#define CEPS_MEM 8
#define NB_DELTA_CEPS 6

#define NB_FEATURES (NB_BANDS+3*NB_DELTA_CEPS+2)

/* Array front-end limits. */
#define ARRAY_CHANNELS_MIN 2
#define ARRAY_CHANNELS_MAX 8
#define ARRAY_MAX_DELAY 120.0f

struct ArrayState;

struct DenoiseState {
  float analysis_mem[FRAME_SIZE];
  float cepstral_mem[CEPS_MEM][NB_BANDS];
  int memid;
  float synthesis_mem[FRAME_SIZE];
  float pitch_buf[PITCH_BUF_SIZE];
  float pitch_enh_buf[PITCH_BUF_SIZE];
  float last_gain;
  int last_period;
  float mem_hp_x[2];
  float lastg[NB_BANDS];
  RNNState rnn;
  /* Set once a frame has been processed (mono or array). Array
     configuration is only allowed before that point. */
  int used;
  /* NULL in plain mono mode; owned by array.c once the array mode is
     configured. The mono and array processing paths never mix. array_dtor
     releases it and is also NULL until array mode is configured, so the
     mono build links with no reference to the array translation unit. */
  struct ArrayState *array;
  void (*array_dtor)(struct ArrayState *ar);
};

/* Shared analysis/synthesis helpers implemented in denoise.c. */
void rnnoise_common_init(void);
void rnnoise_apply_window(float *x);
void rnnoise_forward_transform(kiss_fft_cpx *out, const float *in);
void rnnoise_inverse_transform(float *out, const kiss_fft_cpx *in);
void rnnoise_compute_band_energy(float *bandE, const kiss_fft_cpx *X);
void rnnoise_compute_band_corr(float *bandE, const kiss_fft_cpx *X, const kiss_fft_cpx *P);
void rnnoise_interp_band_gain(float *g, const float *bandE);
void rnnoise_biquad(float *y, float mem[2], const float *x, int N, int stride);
void rnnoise_frame_analysis_mem(float *analysis_mem, kiss_fft_cpx *X, float *Ex, const float *in, int stride);
int rnnoise_frame_features_from_spectrum(DenoiseState *st, kiss_fft_cpx *X, kiss_fft_cpx *P,
                                  float *Ex, float *Ep, float *Exp, float *features, const float *in, int stride);
void rnnoise_frame_synthesis(DenoiseState *st, float *out, const kiss_fft_cpx *y);
void rnnoise_pitch_filter(kiss_fft_cpx *X, const kiss_fft_cpx *P, const float *Ex, const float *Ep,
                  const float *Exp, const float *g);

#endif
