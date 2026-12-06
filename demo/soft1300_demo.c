/*---------------------------------------------------------------------------*\

  FILE........: soft1300_demo.c
  AUTHOR......: Codec 2 contributors
  DATE CREATED: 2026

  Minimal C example for codec2_decode_soft_1300().  It synthesises a
  stream of finite demodulator LLRs (no trained model, just a bounded
  deterministic generator) and writes the decoded 40 ms frames as raw
  16-bit PCM at 8 kHz, printing the ten soft LSP endpoints (Hz) of the
  first frame.

  Build (once the library is built), e.g.:
    cc -std=c99 -I src -I build/src demo/soft1300_demo.c \
       build/src/libcodec2.a -lm -o soft1300_demo
  Run:
    ./soft1300_demo out.raw [nframes] [confidence] [--natural]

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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec2.h"

#define NBITS 52
#define NSAMP 320
#define LLR_LIMIT 30.0f

/* tiny deterministic LCG: the example only needs bounded finite LLRs */
static unsigned long rng = 0x12345678UL;
static float next_llr(float scale) {
  rng = rng * 1103515245UL + 12345UL;
  float u = (float)((rng >> 16) & 0x7fffUL) / 32767.0f; /* [0,1] */
  float v = (2.0f * u - 1.0f) * scale;                  /* [-scale,scale] */
  if (v > LLR_LIMIT) v = LLR_LIMIT;
  if (v < -LLR_LIMIT) v = -LLR_LIMIT;
  return v;
}

int main(int argc, char **argv) {
  const char *out_path;
  FILE *fout;
  struct CODEC2 *c2;
  float llr[NBITS], lsp_hz[10];
  short speech[NSAMP];
  int nframes = 25, natural = 0, f, i;
  float confidence = 6.0f;

  if (argc < 2) {
    fprintf(stderr,
            "usage: %s OutputRawFile [nframes] [confidence] [--natural]\n",
            argv[0]);
    return 1;
  }
  out_path = argv[1];
  for (i = 2; i < argc; i++) {
    if (strcmp(argv[i], "--natural") == 0)
      natural = 1;
    else if (i == 2)
      nframes = atoi(argv[i]);
    else if (i == 3)
      confidence = (float)atof(argv[i]);
  }
  if (nframes < 1 || confidence <= 0.0f || confidence > LLR_LIMIT) {
    fprintf(stderr, "nframes >= 1 and 0 < confidence <= 30 required\n");
    return 1;
  }

  fout = fopen(out_path, "wb");
  if (fout == NULL) {
    perror("fopen");
    return 1;
  }

  c2 = codec2_create(CODEC2_MODE_1300);
  if (c2 == NULL) {
    fprintf(stderr, "codec2_create failed\n");
    return 1;
  }
  if (natural) codec2_set_natural_or_gray(c2, 0); /* default is Gray */

  if (codec2_bits_per_frame(c2) != NBITS ||
      codec2_samples_per_frame(c2) != NSAMP) {
    fprintf(stderr, "unexpected 1300 frame dimensions\n");
    return 1;
  }

  for (f = 0; f < nframes; f++) {
    /* 1300 field layout, MSB first: 4 voicing, 7 Wo, 5 energy, then the
       ten scalar LSP index fields.  Positive LLR => bit 0 more likely,
       negative => bit 1 more likely, zero => hard bit 0. */
    for (i = 0; i < 4; i++)
      llr[i] = -confidence;                  /* favour voiced (bit 1) */
    for (i = 4; i < NBITS; i++) llr[i] = next_llr(confidence);

    if (codec2_decode_soft_1300(c2, speech, llr, NBITS, lsp_hz) != 0) {
      fprintf(stderr, "soft decode failed on frame %d\n", f);
      return 1;
    }
    fwrite(speech, sizeof(short), NSAMP, fout);

    if (f == 0) {
      printf("frame 0 soft LSP endpoints (Hz, prior sigma = 200 Hz):\n");
      for (i = 0; i < 10; i++) printf("  lsp[%d] = %.2f\n", i, lsp_hz[i]);
    }
  }

  printf("wrote %d frames (%d samples) of raw 16-bit 8 kHz PCM to %s\n",
         nframes, nframes * NSAMP, out_path);
  codec2_destroy(c2);
  fclose(fout);
  return 0;
}
