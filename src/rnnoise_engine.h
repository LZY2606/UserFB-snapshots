/*
 * rnnoise_engine.h - shared mono/linked RNNoise frame engine.
 *
 * Both the legacy single-channel rnnoise_process_frame() entry point and
 * the channel-linked rnnoise_linked_process() API run through the same
 * analysis / feature / pitch / enhancement / synthesis logic in
 * denoise.c and pitch.c.  A RnChannel holds the per-channel histories
 * (high-pass state, analysis window memory, original full-rate pitch
 * buffer and WOLA synthesis tail); a RnShared holds the single shared
 * decision state (cepstral history, common pitch period/gain history and
 * the one RNN).
 */
#ifndef RNNOISE_ENGINE_H
#define RNNOISE_ENGINE_H

#include "kiss_fft.h"
#include "rnn_data.h"
#include "linked_obs.h"

#define RN_FRAME_SIZE_SHIFT 2
#define RN_FRAME_SIZE (120<<RN_FRAME_SIZE_SHIFT)        /* 480 */
#define RN_WINDOW_SIZE (2*RN_FRAME_SIZE)                 /* 960 */
#define RN_FREQ_SIZE (RN_FRAME_SIZE + 1)                /* 241 */

#define RN_PITCH_MIN_PERIOD 60
#define RN_PITCH_MAX_PERIOD 768
#define RN_PITCH_FRAME_SIZE 960
#define RN_PITCH_BUF_SIZE (RN_PITCH_MAX_PERIOD+RN_PITCH_FRAME_SIZE) /* 1728 */

#define RN_NB_BANDS 22
#define RN_CEPS_MEM 8
#define RN_NB_DELTA_CEPS 6
#define RN_NB_FEATURES (RN_NB_BANDS+3*RN_NB_DELTA_CEPS+2) /* 42 */

#define RN_MAX_CHANNELS 8

typedef struct {
  float analysis_mem[RN_FRAME_SIZE];       /* overlap memory for analysis window */
  float synthesis_mem[RN_FRAME_SIZE];     /* WOLA overlap-add tail */
  float pitch_buf[RN_PITCH_BUF_SIZE];      /* full-rate HP'd pitch history */
  float mem_hp_x[2];                       /* high-pass biquad state */
} RnChannel;

typedef struct {
  float cepstral_mem[RN_CEPS_MEM][RN_NB_BANDS];
  int memid;
  int last_period;
  float last_gain;
  RNNState rnn;
} RnShared;

/* Initialize the shared FFT/window/DCT tables (idempotent).  Called by
 * state construction so the per-frame path only does transforms. */
void rn_engine_init_tables(void);

/* Run one 480-sample frame for C channels.
 * in[c] / out[c] are planar per-channel buffers of RN_FRAME_SIZE samples.
 * The aggregated statistics, common pitch decision, 42 features, 22 gains
 * and call counters are published through @p obs (may be NULL for the
 * legacy mono API).  Returns the shared VAD probability. */
float rn_engine_process(RnShared *sh, RnChannel *ch, int C,
                        float *const out[], const float *const in[],
                        RnnoiseLinkedObs *obs);

#endif /* RNNOISE_ENGINE_H */
