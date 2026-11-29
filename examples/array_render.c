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

/* Array front-end example: synthesizes a 3-microphone scene (a target
   arriving from the steering direction plus an off-axis interferer and
   per-mic noise), adapts the covariance, then writes the non-silent
   mono f32 PCM output to the given path and reads it back for
   verification. */

#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include "rnnoise.h"
#include "rnnoise_array.h"

#define CHANNELS 3
#define NFRAMES_TRAIN 30
#define NFRAMES_OUT 30
#define NFRAMES (NFRAMES_TRAIN + NFRAMES_OUT)

static unsigned int rng_state = 0x12345678u;

static float rng_noise(void) {
  rng_state = 1103515245u*rng_state + 12345u;
  return (float)((int)(rng_state >> 16) - 16384) * (600.f/16384.f);
}

int main(int argc, char **argv) {
  DenoiseState *st;
  const float delays[CHANNELS] = {0.f, 1.5f, -2.25f};
  const float interferer_delays[CHANNELS] = {0.f, -7.f, 5.5f};
  float *interleaved;
  float *out_frames;
  float *readback;
  FILE *f;
  int frame, n, c, written;
  if (argc != 2) {
    fprintf(stderr, "usage: %s <output f32 mono pcm>\n", argv[0]);
    return 1;
  }
  st = rnnoise_create(NULL);
  if (st == NULL) return 2;
  if (rnnoise_array_configure(st, CHANNELS, delays, 0.25f, 0.02f, 1) != 0) return 3;

  interleaved = (float *)malloc((size_t)NFRAMES*480*CHANNELS*sizeof(float));
  out_frames = (float *)malloc((size_t)NFRAMES_OUT*480*sizeof(float));
  readback = (float *)malloc((size_t)NFRAMES_OUT*480*sizeof(float));
  if (interleaved == NULL || out_frames == NULL || readback == NULL) return 4;

  for (frame = 0; frame < NFRAMES; frame++) {
    for (n = 0; n < 480; n++) {
      long t = (long)frame*480 + n;
      for (c = 0; c < CHANNELS; c++) {
        float target = 7000.f*sinf(2.f*(float)M_PI*(220.f*t/48000.f - 220.f*delays[c]/48000.f))
                     + 3500.f*sinf(2.f*(float)M_PI*(640.f*t/48000.f - 640.f*delays[c]/48000.f));
        float interferer = 5000.f*sinf(2.f*(float)M_PI*(350.f*t/48000.f - 350.f*interferer_delays[c]/48000.f))
                         + 2500.f*sinf(2.f*(float)M_PI*(910.f*t/48000.f - 910.f*interferer_delays[c]/48000.f));
        float v = target + interferer + rng_noise();
        if (v > 32767.f) v = 32767.f;
        if (v < -32768.f) v = -32768.f;
        interleaved[((size_t)frame*480 + n)*CHANNELS + c] = v;
      }
    }
  }

  written = 0;
  for (frame = 0; frame < NFRAMES; frame++) {
    float out[480];
    int learn = frame < NFRAMES_TRAIN;
    float vad = rnnoise_process_array_frame(st, out,
                  interleaved + (size_t)frame*480*CHANNELS, learn);
    if (!isfinite(vad) || vad < 0.f || vad > 1.f) return 5;
    for (n = 0; n < 480; n++) if (!isfinite(out[n])) return 6;
    if (!learn) {
      int nonzero = 0;
      for (n = 0; n < 480; n++) if (out[n] != 0.f) nonzero = 1;
      if (!nonzero) continue;
      for (n = 0; n < 480; n++) out_frames[written*480 + n] = out[n];
      written++;
    }
  }
  if (written == 0) return 7;

  f = fopen(argv[1], "wb");
  if (f == NULL) return 8;
  if (fwrite(out_frames, sizeof(float), (size_t)written*480, f) != (size_t)written*480) return 9;
  if (fclose(f) != 0) return 10;

  f = fopen(argv[1], "rb");
  if (f == NULL) return 11;
  {
    size_t got = fread(readback, sizeof(float), (size_t)written*480, f);
    if (got != (size_t)written*480) return 12;
    if (fclose(f) != 0) return 13;
  }
  for (n = 0; n < written*480; n++) {
    if (readback[n] != out_frames[n]) return 14;
  }

  free(interleaved);
  free(out_frames);
  free(readback);
  rnnoise_destroy(st);
  printf("ARRAY_RENDER_OK frames=%d samples=%d\n", written, written*480);
  return 0;
}
