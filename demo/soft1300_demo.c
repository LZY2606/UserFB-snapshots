/*---------------------------------------------------------------------------*\

  FILE........: soft1300_demo.c
  AUTHOR......: soft LSP task
  DATE CREATED: 2026

  Small example for codec2_decode_soft_1300().  A deterministic, finite
  stream of 52 LLRs per 40 ms frame is generated in process (no channel,
  file input or trained model is needed), decoded with the soft LSP path
  and written as raw 16 bit PCM at 8 kHz, one channel.

  usage: soft1300_demo OutputRawFile [frames]

  See doc/soft1300.md for the 1300 bit field layout and the LLR convention.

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

#include "codec2.h"

#define SOFT1300_NBITS 52
#define SOFT1300_LSP_POS 16 /* 4 voicing + 7 Wo + 5 energy bits */
#define DEFAULT_FRAMES 25

/* deterministic LCG, every produced value is finite and inside the
   [-30, 30] range the decoder accepts */
static unsigned long seed = 0x13001300UL;
static float next_llr(void) {
  seed = seed * 1103515245UL + 12345UL;
  unsigned u = (unsigned)(seed / 65536UL) % 32768u;
  float unit = (float)u / 32767.0f;          /* [0, 1] */
  float magnitude = 0.5f + 7.5f * unit;      /* weak..medium confidence */
  seed = seed * 1103515245UL + 12345UL;
  u = (unsigned)(seed / 65536UL) % 32768u;
  return ((u & 1u) ? -1.0f : 1.0f) * magnitude;
}

/* write one field as strong sign LLRs; negative LLR encodes a hard 1 */
static void write_field(float *llr, int pos, int nbits, unsigned index,
                        int gray) {
  unsigned pat = gray ? ((index >> 1) ^ index) : index;
  int b;
  for (b = 0; b < nbits; b++) {
    int bit = (pat >> (nbits - 1 - b)) & 1;
    llr[pos + b] = bit ? -20.0f : 20.0f;
  }
}

int main(int argc, char *argv[]) {
  struct CODEC2 *c2;
  FILE *fout;
  float llr[SOFT1300_NBITS];
  float lsp_hz[10];
  short speech[320];
  int frames, f, i, rc;

  if (argc < 2) {
    fprintf(stderr, "usage: %s OutputRawFile [frames]\n", argv[0]);
    return 1;
  }
  frames = (argc > 2) ? atoi(argv[2]) : DEFAULT_FRAMES;
  if (frames <= 0) frames = DEFAULT_FRAMES;

  fout = fopen(argv[1], "wb");
  if (fout == NULL) {
    perror("fopen");
    return 1;
  }

  c2 = codec2_create(CODEC2_MODE_1300);
  if (c2 == NULL) {
    fprintf(stderr, "codec2_create(1300) failed\n");
    return 1;
  }

  for (f = 0; f < frames; f++) {
    /* voicing (4 x 1 bit), Wo (7 bits, index 40) and energy (5 bits,
       index 20) are kept confident and voiced; only the 36 LLRs of the
       ten LSP fields carry the soft, finite confidence stream */
    write_field(llr, 0, 4, 0x0fu, 0); /* 1111 -> every subframe voiced */
    write_field(llr, 4, 7, 40u, 1);  /* Gray coded Wo index */
    write_field(llr, 11, 5, 20u, 1); /* Gray coded energy index */
    for (i = SOFT1300_LSP_POS; i < SOFT1300_NBITS; i++) llr[i] = next_llr();

    rc = codec2_decode_soft_1300(c2, speech, llr, SOFT1300_NBITS, lsp_hz);
    if (rc != 0) {
      fprintf(stderr, "codec2_decode_soft_1300() failed at frame %d\n", f);
      codec2_destroy(c2);
      fclose(fout);
      return 1;
    }

    if (f == 0) {
      printf("first soft LSP endpoint (Hz):");
      for (i = 0; i < 10; i++) printf(" %.1f", lsp_hz[i]);
      printf("\n");
    }

    if ((int)fwrite(speech, sizeof(short), 320, fout) != 320) {
      perror("fwrite");
      codec2_destroy(c2);
      fclose(fout);
      return 1;
    }
  }

  printf("wrote %d frames (%d samples) of raw S16 LE 8 kHz PCM to %s\n",
         frames, frames * 320, argv[1]);

  codec2_destroy(c2);
  fclose(fout);
  return 0;
}
