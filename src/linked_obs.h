/*
 * linked_obs.h - read-only instrumentation for the linked RNNoise path.
 *
 * This header is NOT part of the public library ABI (it lives in src/ and
 * is only used by the task test build, which links the static library).
 * It exposes the real aggregated statistics, the common pitch decision,
 * the 42 features, the 22 neural gains and transform/network call counts
 * of the most recent rnnoise_linked_process() call.  Nothing here changes
 * the behaviour or the public rnnoise_linked.h API.
 */
#ifndef RNNOISE_LINKED_OBS_H
#define RNNOISE_LINKED_OBS_H

#include <stddef.h>

#define RN_OBS_MAX_CHANNELS 8
#define RN_OBS_BANDS 22
#define RN_OBS_FEATURES 42
#define RN_OBS_FREQ 481 /* WINDOW_SIZE/2 + 1 with WINDOW_SIZE == 960 */

struct RnnoiseLinkedState;

typedef struct RnnoiseLinkedObs {
  /* Lifetime counters (reset by rnnoise_linked_reset). */
  unsigned long frames;            /* successful process() calls */
  unsigned long fft_analysis;      /* per-channel analysis FFTs */
  unsigned long fft_pitch;         /* per-channel period-spectrum FFTs */
  unsigned long fft_synthesis;     /* per-channel inverse FFTs */
  unsigned long rnn_calls;         /* shared RNN evaluations (one per active frame) */
  unsigned long silence_frames;    /* frames that took the full-silence branch */
  int channels;

  /* Most recent frame decisions / statistics. */
  int last_period;                 /* common full-rate pitch period */
  float last_pitch_gain;           /* common remove_doubling gain */
  float last_vad;                  /* shared VAD probability */
  int last_silence;                /* 1 if the last frame was the silence branch */

  float Ex[RN_OBS_BANDS];          /* aggregated band energy  mean_c Ex_c */
  float Ep[RN_OBS_BANDS];          /* aggregated period energy mean_c Ep_c */
  float Cxp[RN_OBS_BANDS];         /* aggregated real band corr mean_c Cxp_c */
  float Exp[RN_OBS_BANDS];         /* Cxp / sqrt(.001 + Ex*Ep) */

  float Ex_c[RN_OBS_MAX_CHANNELS][RN_OBS_BANDS];
  float Ep_c[RN_OBS_MAX_CHANNELS][RN_OBS_BANDS];
  float Cxp_c[RN_OBS_MAX_CHANNELS][RN_OBS_BANDS];

  float features[RN_OBS_FEATURES]; /* 42 feature vector actually fed to the RNN */
  float gains[RN_OBS_BANDS];       /* 22 raw RNN gains */

  float r_band[RN_OBS_BANDS];      /* common pitch-enhancement coefficients */
  float rf[RN_OBS_FREQ];           /* interpolated enhancement coefficients */
  float newE[RN_OBS_BANDS];        /* aggregated enhanced band energy */
  float newE_c[RN_OBS_MAX_CHANNELS][RN_OBS_BANDS];
  float norm_band[RN_OBS_BANDS];   /* common energy normalization */
  float normf[RN_OBS_FREQ];        /* interpolated normalization */
  float gf[RN_OBS_FREQ];           /* interpolated shared neural mask */

  float common_ac[5];              /* mean per-channel autocorrelation -> common LPC */
  float common_lpc2[5];            /* the single common whitening FIR coefficients */
} RnnoiseLinkedObs;

/* Returns the observation block owned by @p st, or NULL if @p st is NULL.
 * The pointer stays valid until destroy (reset only zeroes the
 * contents; the storage lives inside the state).  Read-only for callers. */
const RnnoiseLinkedObs *rnnoise_linked_observations(const struct RnnoiseLinkedState *st);

#endif /* RNNOISE_LINKED_OBS_H */
