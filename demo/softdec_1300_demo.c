/*---------------------------------------------------------------------------*\

  FILE........: softdec_1300_demo.c
  AUTHOR......: soft LSP decoding for Codec2 1300 bit/s
  DATE CREATED: 2026

  Minimal C example for codec2_decode_soft_1300().  It synthesises a
  stream of finite LLR frames (no demodulator or trained model needed)
  and writes the decoded 320 sample/frame output as raw 16-bit PCM.

  Build (see demo/CMakeLists.txt) or directly:
    cc -std=c99 -I src softdec_1300_demo.c -lcodec2 -lm -o softdec_1300_demo

  Run:
    ./softdec_1300_demo out.raw [frames] [confidence]

  The LLR convention matches c2enc/c2dec --softdec:
    positive LLR => bit 0 more likely, negative => bit 1 more likely,
    zero => hard bit 0; magnitudes are log-likelihood ratios clipped
    internally to [-30, 30].

\*---------------------------------------------------------------------------*/

/*
  All rights reserved.

  This program is free software; you can redistribute it and/or modify
  it under the terms of the GNU Lesser General Public License version 2.1, as
  published by the Free Software Foundation.  This program is
  distributed in the hope that it will be useful, but WITHOUT ANY
  WARRANTY; without even the implied warranty of MERCHANTABILITY or
  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public
  License for more details.

  You should have received a copy of the GNU Lesser General Public License
  along with this program; if not, see <http://www.gnu.org/licenses/>.
*/

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "codec2.h"

#define LLR_NBITS 52
#define LLR_CLIP 30.0f

/* deterministic, always finite LLR for bit i of frame fr.  The sign
   pattern walks through a slow bit sequence while the magnitude varies
   per bit, so two symbols with the same sign but different confidence
   really do produce different spectral endpoints. */
static float demo_llr(int fr, int i) {
  float sign = ((fr * 7 + i * 3) % 2) ? -1.0f : 1.0f;
  float mag = 6.0f + 4.0f * sinf(0.31f * i + 0.7f * fr);
  float v = sign * mag;
  if (v > LLR_CLIP) v = LLR_CLIP;
  if (v < -LLR_CLIP) v = -LLR_CLIP;
  return v;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "softdec_1300_demo.raw";
  int frames = argc > 2 ? atoi(argv[2]) : 25;
  float confidence = argc > 3 ? (float)atof(argv[3]) : 1.0f;
  struct CODEC2 *c2;
  FILE *fout;
  float llr[LLR_NBITS];
  float lsp_hz[10];
  short speech[320];
  int fr, i, rc;

  if (frames <= 0) frames = 25;

  c2 = codec2_create(CODEC2_MODE_1300);
  if (c2 == NULL) {
    fprintf(stderr, "codec2_create failed\n");
    return 1;
  }
  if (codec2_bits_per_frame(c2) != LLR_NBITS ||
      codec2_samples_per_frame(c2) != 320) {
    fprintf(stderr, "unexpected 1300 frame geometry\n");
    codec2_destroy(c2);
    return 1;
  }

  fout = fopen(path, "wb");
  if (fout == NULL) {
    fprintf(stderr, "cannot open %s\n", path);
    codec2_destroy(c2);
    return 1;
  }

  for (fr = 0; fr < frames; fr++) {
    for (i = 0; i < LLR_NBITS; i++) {
      llr[i] = demo_llr(fr, i) * confidence;
      if (!isfinite(llr[i])) llr[i] = 0.0f; /* guarantee finite input */
    }
    rc = codec2_decode_soft_1300(c2, speech, llr, LLR_NBITS, lsp_hz);
    if (rc != 0) {
      fprintf(stderr, "frame %d rejected (rc=%d)\n", fr, rc);
      fclose(fout);
      codec2_destroy(c2);
      return 1;
    }
    if (fr == 0) {
      fprintf(stderr, "frame 0 soft LSP endpoints (Hz):");
      for (i = 0; i < 10; i++) fprintf(stderr, " %.1f", lsp_hz[i]);
      fprintf(stderr, "\n");
    }
    fwrite(speech, sizeof(short), 320, fout);
  }

  fprintf(stderr, "wrote %d frames (%d samples) of raw 16-bit PCM to %s\n",
          frames, frames * 320, path);
  fclose(fout);
  codec2_destroy(c2);
  return 0;
}
