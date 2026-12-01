/*
Copyright (c) 2015, Cisco Systems
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

/*
 * End-to-end demonstration of the THOR_PROTECT_V1 extension.
 *
 * Generates six 96x64 I420 frames with moving colour texture and small
 * high-contrast glyph-like detail, builds a protection map whose windows
 * move across the 64x64 superblock boundaries, drives the real Thorenc and
 * Thordec binaries, then verifies:
 *   - file lengths,
 *   - every protected sample is reconstructed bit exact on both sides,
 *   - encoder and decoder reconstructions agree everywhere,
 *   - unprotected samples remain lossy coded.
 *
 * Usage: protect_demo <output_dir>
 * The encoder/decoder paths and the codec arguments follow the task spec:
 *   -qp 32 -log2_sb_size 6 -deblocking 1 -clpf 1 -cdef 0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define W 96
#define H 64
#define NFRAMES 6
#define CELLS_X (W / 8)
#define CELLS_Y (H / 8)

static int run_cmd(const char *cmd)
{
  int rc = system(cmd);
  return rc == -1 ? -1 : WEXITSTATUS(rc);
}

static uint8_t clip8(int v)
{
  return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

/* Generate one I420 frame.  Luma combines a moving gradient, drifting
   rectangles and thin alternating lines (the "small text / fine detail"). */
static void generate_frame(uint8_t *y, uint8_t *u, uint8_t *v, int k)
{
  for (int yy = 0; yy < H; yy++) {
    for (int xx = 0; xx < W; xx++) {
      int sx = (xx + 4 * k) % W;
      int val = 32 + ((sx * 3 + yy * 2) & 127);
      /* Moving high-contrast band (fine glyph-like detail). */
      int band_x0 = 16 + 3 * k;
      if (xx >= band_x0 && xx < band_x0 + 24 &&
          (yy >= 8 && yy < 32)) {
        int on = ((xx - band_x0) ^ (yy & 7)) & 1;
        val = on ? 232 : 24;
      }
      /* Thin vertical strokes in the far-right region. */
      if (xx >= W - 16 && ((xx + yy + k) & 3) == 0)
        val = 240;
      if (xx >= W - 16 && ((xx + yy + k) & 3) == 1)
        val = 16;
      y[yy * W + xx] = clip8(val);
    }
  }
  for (int yy = 0; yy < H / 2; yy++) {
    for (int xx = 0; xx < W / 2; xx++) {
      u[yy * (W / 2) + xx] = clip8(80 + ((xx * 5 + k * 7) & 95));
      v[yy * (W / 2) + xx] = clip8(90 + ((yy * 6 + k * 11) & 95));
    }
  }
}

static void write_i420(FILE *f, const uint8_t *y, const uint8_t *u,
                       const uint8_t *v)
{
  fwrite(y, 1, W * H, f);
  fwrite(u, 1, (W / 2) * (H / 2), f);
  fwrite(v, 1, (W / 2) * (H / 2), f);
}

static uint8_t *read_file(const char *path, size_t *len)
{
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *buf = (uint8_t *)malloc((size_t)n);
  if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
    free(buf); fclose(f); return NULL;
  }
  fclose(f);
  *len = (size_t)n;
  return buf;
}

int main(int argc, char **argv)
{
  if (argc < 2) {
    fprintf(stderr, "usage: %s <output_dir>\n", argv[0]);
    return 2;
  }
  const char *dir = argv[1];
  char path[1024], cmd[2048];

  /* Ensure the output directory exists. */
  char mkdir_cmd[1100];
  snprintf(mkdir_cmd, sizeof(mkdir_cmd), "mkdir -p %s", dir);
  if (system(mkdir_cmd) != 0) {
    fprintf(stderr, "cannot create output directory %s\n", dir);
    return 1;
  }

  const char *enc = getenv("THOR_ENC_BIN");
  const char *dec = getenv("THOR_DEC_BIN");
  if (!enc) enc = "Thorenc";
  if (!dec) dec = "Thordec";

  /* 1. Generate input.yuv. */
  snprintf(path, sizeof(path), "%s/input.yuv", dir);
  FILE *inf = fopen(path, "wb");
  if (!inf) { perror("input.yuv"); return 1; }
  uint8_t *ybuf = (uint8_t *)malloc(W * H);
  uint8_t *ubuf = (uint8_t *)malloc((W / 2) * (H / 2));
  uint8_t *vbuf = (uint8_t *)malloc((W / 2) * (H / 2));
  for (int k = 0; k < NFRAMES; k++) {
    generate_frame(ybuf, ubuf, vbuf, k);
    write_i420(inf, ybuf, ubuf, vbuf);
  }
  fclose(inf);

  /* 2. Generate mask.txt: moving windows crossing the x=64 SB boundary. */
  snprintf(path, sizeof(path), "%s/mask.txt", dir);
  FILE *mf = fopen(path, "wb");
  if (!mf) { perror("mask.txt"); return 1; }
  fprintf(mf, "THOR_PROTECT_V1 %d %d %d\n", W, H, NFRAMES);
  uint8_t *map = (uint8_t *)malloc((size_t)CELLS_X * CELLS_Y);
  int protected_seen = 0;
  for (int k = 0; k < NFRAMES; k++) {
    memset(map, 0, (size_t)CELLS_X * CELLS_Y);
    /* Window straddles cell column 8 (luma x=64). */
    int x0 = 6 + k;               /* 6..11, window [x0, x0+3) crosses col 8 */
    for (int yy = 1; yy <= 3; yy++)
      for (int xx = x0; xx < x0 + 3 && xx < CELLS_X; xx++)
        map[yy * CELLS_X + xx] = 1;
    /* Second moving window near the bottom. */
    int x1 = (9 - k);             /* moves left, also crosses col 8 early */
    for (int yy = 5; yy <= 6; yy++)
      for (int xx = x1; xx < x1 + 2 && xx < CELLS_X; xx++)
        if (xx >= 0) map[yy * CELLS_X + xx] = 1;
    for (int i = 0; i < CELLS_X * CELLS_Y; i++) {
      fprintf(mf, "%d ", map[i]);
      protected_seen += map[i];
    }
    fprintf(mf, "\n");
  }
  fclose(mf);
  if (!protected_seen) {
    fprintf(stderr, "mask has no protected cells\n");
    return 1;
  }

  /* 3. Run the real encoder with the mandated settings. */
  snprintf(cmd, sizeof(cmd),
           "%s -if %s/input.yuv -of %s/stream.bit -rf %s/encoder.yuv "
           "-width %d -height %d -n %d -qp 32 -log2_sb_size 6 "
           "-deblocking 1 -clpf 1 -cdef 0 -encoder_speed 2 "
           "-enable_cfl_intra 0 -enable_cfl_inter 0 -num_reorder_pics 0 "
           "-interp_ref 0 -protect %s/mask.txt > %s/encoder.log 2>&1",
           enc, dir, dir, dir, W, H, NFRAMES, dir, dir);
  if (run_cmd(cmd) != 0) {
    fprintf(stderr, "encoder failed\n");
    return 1;
  }

  /* 4. Run the real decoder. */
  snprintf(cmd, sizeof(cmd),
           "%s %s/stream.bit %s/decoded.yuv > %s/decoder.log 2>&1",
           dec, dir, dir, dir);
  if (run_cmd(cmd) != 0) {
    fprintf(stderr, "decoder failed\n");
    return 1;
  }

  /* 5. Verify lengths and pixel fidelity. */
  const size_t frame_bytes = (size_t)W * H * 3 / 2;
  size_t li, le, ld;
  snprintf(path, sizeof(path), "%s/input.yuv", dir);
  uint8_t *inp = read_file(path, &li);
  snprintf(path, sizeof(path), "%s/encoder.yuv", dir);
  uint8_t *encbuf = read_file(path, &le);
  snprintf(path, sizeof(path), "%s/decoded.yuv", dir);
  uint8_t *decbuf = read_file(path, &ld);
  if (!inp || !encbuf || !decbuf) {
    fprintf(stderr, "missing output files\n");
    return 1;
  }
  if (li != frame_bytes * NFRAMES || le != li || ld != li) {
    fprintf(stderr, "length mismatch input=%zu encoder=%zu decoder=%zu\n",
            li, le, ld);
    return 1;
  }

  /* Re-read the map for independent checking. */
  snprintf(path, sizeof(path), "%s/mask.txt", dir);
  FILE *mf2 = fopen(path, "rb");
  char tag[32];
  int mw, mh, mn;
  if (fscanf(mf2, "%31s %d %d %d", tag, &mw, &mh, &mn) != 4 ||
      strcmp(tag, "THOR_PROTECT_V1") || mw != W || mh != H || mn != NFRAMES) {
    fprintf(stderr, "bad map header\n");
    return 1;
  }
  size_t cells_per = (size_t)CELLS_X * CELLS_Y;
  uint8_t *allcells = (uint8_t *)malloc(cells_per * NFRAMES);
  for (size_t i = 0; i < cells_per * NFRAMES; i++) {
    int bv;
    if (fscanf(mf2, "%d", &bv) != 1 || (bv != 0 && bv != 1)) {
      fprintf(stderr, "bad map entry\n");
      return 1;
    }
    allcells[i] = (uint8_t)bv;
  }
  fclose(mf2);

  int protected_samples = 0, protected_bad = 0;
  int encdec_bad = 0, lossy_samples = 0;
  int first_frame = -1, first_plane = -1, first_x = -1, first_y = -1;
  for (int f = 0; f < NFRAMES; f++) {
    for (int plane = 0; plane < 3; plane++) {
      int pw = plane == 0 ? W : W / 2;
      int ph = plane == 0 ? H : H / 2;
      size_t base = (size_t)f * frame_bytes +
                    (plane == 0 ? 0 : W * H + (plane - 1) * (W / 2 * H / 2));
      int shift = plane == 0 ? 0 : 1;
      for (int yy = 0; yy < ph; yy++) {
        for (int xx = 0; xx < pw; xx++) {
          size_t idx = base + (size_t)yy * pw + xx;
          int a = inp[idx], b = encbuf[idx], c = decbuf[idx];
          int cell = allcells[f * cells_per +
                              ((yy << shift) / 8) * CELLS_X +
                              ((xx << shift) / 8)];
          if (b != c && !encdec_bad) {
            encdec_bad = 1;
            first_frame = f; first_plane = plane;
            first_x = xx; first_y = yy;
          }
          if (cell) {
            protected_samples++;
            if (c != a && !protected_bad) {
              protected_bad = 1;
              first_frame = f; first_plane = plane;
              first_x = xx; first_y = yy;
            }
          } else if (c != a) {
            lossy_samples++;
          }
        }
      }
    }
  }

  int rc = 0;
  if (encdec_bad) {
    fprintf(stderr, "encoder/decoder mismatch first at frame=%d plane=%d x=%d y=%d\n",
            first_frame, first_plane, first_x, first_y);
    rc = 1;
  }
  if (protected_bad) {
    fprintf(stderr, "protected sample changed first at frame=%d plane=%d x=%d y=%d\n",
            first_frame, first_plane, first_x, first_y);
    rc = 1;
  }
  if (protected_samples == 0) {
    fprintf(stderr, "no protected samples were checked\n");
    rc = 1;
  }
  if (lossy_samples == 0) {
    fprintf(stderr, "unprotected region was not lossy coded\n");
    rc = 1;
  }
  printf("PROTECT_DEMO_OK frames=%d protected_samples=%d protected_bad=%d "
         "encdec_bad=%d lossy_samples=%d\n",
         NFRAMES, protected_samples, protected_bad, encdec_bad, lossy_samples);

  free(inp); free(encbuf); free(decbuf);
  free(ybuf); free(ubuf); free(vbuf); free(map); free(allcells);
  return rc;
}
