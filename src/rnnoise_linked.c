/*
 * rnnoise_linked.c - channel-linked RNNoise entry points.
 *
 * The state owns C fixed per-channel RnChannel workspaces plus one
 * RnShared decision block and the read-only observation block.  All
 * storage is allocated once in rnnoise_linked_create(); process() and
 * reset() never call malloc/free.
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "rnnoise_linked.h"
#include "rnnoise_engine.h"
#include "linked_obs.h"

#define LINKED_FRAMES 480
#define LINKED_MAX_CHANNELS 8
#define LINKED_SAMPLE_LIMIT 32768.0f

struct RnnoiseLinkedState {
  int channels;
  RnChannel ch[LINKED_MAX_CHANNELS];
  RnShared sh;
  RnnoiseLinkedObs obs;
};

const RnnoiseLinkedObs *rnnoise_linked_observations(const RnnoiseLinkedState *st) {
  if (st == NULL) return NULL;
  return &st->obs;
}

RnnoiseLinkedState *rnnoise_linked_create(int channels) {
  RnnoiseLinkedState *st;
  if (channels < 1 || channels > LINKED_MAX_CHANNELS) return NULL;
  st = (RnnoiseLinkedState *)calloc(1, sizeof(*st));
  if (st == NULL) return NULL;
  st->channels = channels;
  rn_engine_init_tables();
  st->obs.channels = channels;
  return st;
}

void rnnoise_linked_destroy(RnnoiseLinkedState *st) {
  /* The state is one single allocation; the embedded workspaces have no
   * separately owned heap memory (FFT tables are global and shared). */
  free(st);
}

int rnnoise_linked_reset(RnnoiseLinkedState *st) {
  int channels;
  if (st == NULL) return -1;
  channels = st->channels;
  /* Clear every per-channel history, the shared decision state and the
   * observation counters, then restore the channel count.  No allocation. */
  memset(st->ch, 0, sizeof(st->ch));
  memset(&st->sh, 0, sizeof(st->sh));
  memset(&st->obs, 0, sizeof(st->obs));
  st->channels = channels;
  st->obs.channels = channels;
  return 0;
}

int rnnoise_linked_process(RnnoiseLinkedState *st, float *out,
                           const float *in, float *vad) {
  int c, i;
  float planar_in[LINKED_MAX_CHANNELS * LINKED_FRAMES];
  float planar_out[LINKED_MAX_CHANNELS * LINKED_FRAMES];
  const float *inp[LINKED_MAX_CHANNELS];
  float *outp[LINKED_MAX_CHANNELS];
  float vad_value;
  int channels;

  /* Pointer / state checks first. */
  if (st == NULL || out == NULL || in == NULL || vad == NULL) return -1;
  channels = st->channels;
  if (channels < 1 || channels > LINKED_MAX_CHANNELS) return -1;

  /* Validate every input sample (finiteness and the 16-bit-PCM amplitude
   * range) BEFORE any state advances or output buffer is touched. */
  for (i = 0; i < channels * LINKED_FRAMES; i++) {
    float v = in[i];
    if (!isfinite(v) || v < -LINKED_SAMPLE_LIMIT || v > LINKED_SAMPLE_LIMIT)
      return -1;
  }

  /* Deinterleave into planar staging.  This also makes in == out safe:
   * all input is copied before any output sample is written. */
  for (c = 0; c < channels; c++) {
    inp[c] = &planar_in[c * LINKED_FRAMES];
    outp[c] = &planar_out[c * LINKED_FRAMES];
    for (i = 0; i < LINKED_FRAMES; i++)
      planar_in[c * LINKED_FRAMES + i] = in[i * channels + c];
  }

  vad_value = rn_engine_process(&st->sh, st->ch, channels, outp, inp, &st->obs);

  /* Interleave the planar results into the caller's output. */
  for (c = 0; c < channels; c++) {
    for (i = 0; i < LINKED_FRAMES; i++)
      out[i * channels + c] = planar_out[c * LINKED_FRAMES + i];
  }
  *vad = vad_value;
  return 0;
}
