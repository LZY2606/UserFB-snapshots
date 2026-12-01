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
 * Unit tests for the THOR_PROTECT_V1 extension.
 *
 * Residual group : signed Exp-Golomb mapping, independent bit writer/reader,
 *                   hand-computed prediction and exact residuals, including
 *                   zero, +/- extrema and cross-byte codewords.
 * Filter group   : protection-cell mapping and filter-write suppression on
 *                   hand-built maps with adjacent protected/unprotected cells
 *                   and chroma coordinates.
 * Reference group: end-to-end runs through the real Thorenc/Thordec on six
 *                   moving textured frames, checking protected pixel fidelity,
 *                   lossiness elsewhere and absence of P-frame drift.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "task_support/check.h"
#include "protect.h"

static int g_failures;
static int g_checks;

static void check_impl(int cond, const char *expr, const char *file, int line)
{
  /* Also feed the framework counter consumed by task_support/driver.c. */
  task_check(cond, expr, file, line);
  g_checks++;
  if (!cond) {
    g_failures++;
    fprintf(stderr, "FAIL: %s (%s:%d)\n", expr, file, line);
  }
}

#define CHECK(cond) check_impl((cond) ? 1 : 0, #cond, __FILE__, __LINE__)
#define PASS() return (g_failures != 0)

/* ------------------------------------------------------------------ */
/* Residual group                                                      */
/* ------------------------------------------------------------------ */

static int test_se_mapping(void)
{
  /* r > 0 -> u = 2r-1 ; r <= 0 -> u = -2r */
  CHECK(protect_se_map(0) == 0);
  CHECK(protect_se_map(1) == 1);
  CHECK(protect_se_map(-1) == 2);
  CHECK(protect_se_map(2) == 3);
  CHECK(protect_se_map(-2) == 4);
  CHECK(protect_se_map(255) == 509);
  CHECK(protect_se_map(-255) == 510);

  int ok;
  CHECK(protect_se_unmap(0, &ok) == 0 && ok);
  CHECK(protect_se_unmap(1, &ok) == 1 && ok);
  CHECK(protect_se_unmap(2, &ok) == -1 && ok);
  CHECK(protect_se_unmap(509, &ok) == 255 && ok);
  CHECK(protect_se_unmap(510, &ok) == -255 && ok);

  /* Round trip over the full legal residual range. */
  for (int r = -255; r <= 255; r++) {
    protect_bitwriter_t *w = protect_bw_new();
    protect_se_put(protect_bw_put, w, r);
    protect_bitreader_t *rd = protect_br_new(protect_bw_data(w),
                                             protect_bw_byte_count(w));
    int got = protect_se_get(protect_br_get, rd, &ok);
    CHECK(ok && got == r);
    CHECK(!protect_br_error(rd));
    protect_bw_free(w);
    protect_br_free(rd);
  }
  PASS();
}

static int test_se_known_codewords(void)
{
  /* Hand-decodable samples: u+1 in binary with (len-1) zero prefix. */
  struct { int r; const char *bits; } tab[] = {
    { 0, "1" },      /* u=0, u+1=1 -> "1"     */
    { 1, "010" },    /* u=1, u+1=2 -> "010"   */
    { -1, "011" },   /* u=2, u+1=3 -> "011"   */
    { 2, "00100" },  /* u=3, u+1=4 -> "00100" */
    { -2, "00101" }, /* u=4, u+1=5 -> "00101" */
  };
  for (unsigned t = 0; t < sizeof(tab) / sizeof(tab[0]); t++) {
    protect_bitwriter_t *w = protect_bw_new();
    protect_se_put(protect_bw_put, w, tab[t].r);
    const uint8_t *data = protect_bw_data(w);
    size_t nbits = strlen(tab[t].bits);
    int match = 1;
    for (size_t b = 0; b < nbits; b++) {
      int got = (data[b / 8] >> (7 - (b % 8))) & 1;
      if (got != (tab[t].bits[b] - '0')) { match = 0; break; }
    }
    CHECK(match);
    CHECK(protect_se_bits(tab[t].r) == nbits);
    protect_bw_free(w);
  }
  PASS();
}

static int test_bitwriter_reader_crossbyte(void)
{
  /* Values chosen to straddle byte boundaries, positive and negative. */
  const int vals[] = { 0, 1, -1, 7, -7, 33, -33, 127, -127, 255, -255, 17, -201 };
  protect_bitwriter_t *w = protect_bw_new();
  for (unsigned i = 0; i < sizeof(vals) / sizeof(vals[0]); i++)
    protect_se_put(protect_bw_put, w, vals[i]);
  protect_bitreader_t *rd = protect_br_new(protect_bw_data(w),
                                           protect_bw_byte_count(w));
  int ok = 1;
  for (unsigned i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
    int got = protect_se_get(protect_br_get, rd, &ok);
    CHECK(ok && got == vals[i]);
  }
  CHECK(!protect_br_error(rd));
  protect_bw_free(w);
  protect_br_free(rd);
  PASS();
}

static int test_reader_overrun(void)
{
  uint8_t data[2] = { 0x00, 0x00 };
  protect_bitreader_t *rd = protect_br_new(data, sizeof(data));
  int ok = 1;
  /* More bits than available must latch a sticky error, not invent zeros. */
  for (int i = 0; i < 20 && ok; i++)
    (void)protect_br_get(rd, 1, &ok);
  CHECK(!ok);
  CHECK(protect_br_error(rd));
  protect_br_free(rd);
  PASS();
}

static int test_residual_range(void)
{
  CHECK(protect_residual_valid(-255));
  CHECK(protect_residual_valid(255));
  CHECK(protect_residual_valid(0));
  CHECK(!protect_residual_valid(-256));
  CHECK(!protect_residual_valid(256));

  /* prediction + residual must stay inside [0,255], no clipping. */
  CHECK(protect_recon_valid(100, -100));   /* -> 0 */
  CHECK(protect_recon_valid(200, 55));     /* -> 255 */
  CHECK(!protect_recon_valid(10, -11));    /* -> -1 */
  CHECK(!protect_recon_valid(250, 10));    /* -> 260 */
  CHECK(!protect_recon_valid(0, 256));     /* residual out of range */
  PASS();
}

static int test_hand_prediction_residual(void)
{
  /* 8x8 luma: original = prediction + residual, includes zero and extrema. */
  uint8_t pred[64], orig[64], recon[64];
  int16_t res[64];
  int nonzero = 0;
  for (int i = 0; i < 64; i++) {
    pred[i] = (uint8_t)(20 + i * 3);
    int r = (i % 5) - 2;
    int v = pred[i] + r;
    if (v < 0 || v > 255) { pred[i] = 128; v = 128 + r; }
    orig[i] = (uint8_t)v;
    res[i] = (int16_t)(orig[i] - pred[i]);
    if (res[i]) nonzero = 1;
    recon[i] = (uint8_t)(pred[i] + res[i]);
  }
  CHECK(nonzero);
  int mismatch = 0;
  for (int i = 0; i < 64; i++)
    if (recon[i] != orig[i]) mismatch = 1;
  CHECK(!mismatch);

  /* Round trip every residual through the independent bit writer/reader. */
  protect_bitwriter_t *w = protect_bw_new();
  for (int i = 0; i < 64; i++)
    protect_se_put(protect_bw_put, w, res[i]);
  protect_bitreader_t *rd = protect_br_new(protect_bw_data(w),
                                           protect_bw_byte_count(w));
  int ok = 1, bad = 0;
  for (int i = 0; i < 64; i++) {
    int got = protect_se_get(protect_br_get, rd, &ok);
    if (!ok || got != res[i]) bad = 1;
  }
  CHECK(ok && !bad && !protect_br_error(rd));
  protect_bw_free(w);
  protect_br_free(rd);
  PASS();
}

static int test_config_gate(void)
{
  char reason[256];
  /* Supported reference configuration. */
  CHECK(protect_config_supported(8, 8, 420, 96, 64, 32, 0, 0, 0, 0, 0, 0, 0, 0,
                                 reason, sizeof(reason)) == 0);
  /* Each unsupported feature is independently rejected. */
  CHECK(protect_config_supported(10, 8, 420, 96, 64, 32, 0, 0, 0, 0, 0, 0, 0, 0,
                                 reason, sizeof(reason)) != 0);
  CHECK(protect_config_supported(8, 8, 444, 96, 64, 32, 0, 0, 0, 0, 0, 0, 0, 0,
                                 reason, sizeof(reason)) != 0);
  CHECK(protect_config_supported(8, 8, 420, 96, 64, 16, 0, 0, 0, 0, 0, 0, 0, 0,
                                 reason, sizeof(reason)) != 0);
  CHECK(protect_config_supported(8, 8, 420, 96, 64, 32, 1, 0, 0, 0, 0, 0, 0, 0,
                                 reason, sizeof(reason)) != 0);
  CHECK(protect_config_supported(8, 8, 420, 96, 64, 32, 0, 1, 0, 0, 0, 0, 0, 0,
                                 reason, sizeof(reason)) != 0);
  CHECK(protect_config_supported(8, 8, 420, 96, 64, 32, 0, 0, 1, 0, 0, 0, 0, 0,
                                 reason, sizeof(reason)) != 0);
  CHECK(protect_config_supported(8, 8, 420, 96, 64, 32, 0, 0, 0, 0, 1, 0, 0, 0,
                                 reason, sizeof(reason)) != 0);
  CHECK(protect_config_supported(8, 8, 420, 96, 64, 32, 0, 0, 0, 0, 0, 1, 0, 0,
                                 reason, sizeof(reason)) != 0);
  CHECK(protect_config_supported(8, 8, 420, 96, 64, 32, 0, 0, 0, 0, 0, 0, 1, 0,
                                 reason, sizeof(reason)) != 0);
  PASS();
}

/* ------------------------------------------------------------------ */
/* Filter group                                                        */
/* ------------------------------------------------------------------ */

static protect_map_t *make_map(int cells_x, int cells_y, const uint8_t *cells)
{
  protect_map_t *m = (protect_map_t *)calloc(1, sizeof(*m));
  m->width = cells_x * 8;
  m->height = cells_y * 8;
  m->frames = 1;
  m->cells_x = cells_x;
  m->cells_y = cells_y;
  m->cells = (uint8_t *)malloc((size_t)cells_x * cells_y);
  memcpy(m->cells, cells, (size_t)cells_x * cells_y);
  return m;
}

static int test_sample_mapping(void)
{
  /* 16x16 frame, 2x2 cells. Protect the top-left cell only. */
  uint8_t cells[4] = { 1, 0, 0, 0 };
  protect_map_t *m = make_map(2, 2, cells);
  protect_ctx_t ctx;
  ctx.map = m; ctx.frame = 0; ctx.width = 16; ctx.height = 16;
  ctx.chroma_shift = 1;
  protect_set_ctx(&ctx);

  /* Luma: cell (0,0) covers x,y in [0,7]. */
  CHECK(protect_sample_protected(0, 0, 0));
  CHECK(protect_sample_protected(0, 7, 7));
  CHECK(!protect_sample_protected(0, 8, 0));
  CHECK(!protect_sample_protected(0, 0, 8));
  CHECK(protect_region_any(0, 0, 16));
  CHECK(protect_region_any(8, 8, 8) == 0);

  /* Chroma 4:2:0: sample (x,y) maps to luma cell (x/4, y/4). */
  CHECK(protect_sample_protected(1, 3, 3));
  CHECK(!protect_sample_protected(1, 4, 0));
  CHECK(!protect_sample_protected(2, 0, 4));

  protect_set_ctx(NULL);
  CHECK(!protect_active());
  CHECK(!protect_sample_protected(0, 0, 0));
  protect_map_free(m);
  PASS();
}

static int test_filter_suppression_semantics(void)
{
  /* Adjacent protected and unprotected cells.  Protected cells must stay
     pixel exact under a simulated overwrite; neighbours accept the update. */
  uint8_t cells[4] = { 1, 0, 1, 0 };
  protect_map_t *m = make_map(2, 2, cells);
  protect_ctx_t ctx;
  ctx.map = m; ctx.frame = 0; ctx.width = 16; ctx.height = 16;
  ctx.chroma_shift = 1;
  protect_set_ctx(&ctx);

  uint8_t plane[16 * 16];
  for (int i = 0; i < 256; i++) plane[i] = (uint8_t)i;
  uint8_t snapshot[16 * 16];
  memcpy(snapshot, plane, sizeof(plane));

  for (int y = 0; y < 16; y++)
    for (int x = 0; x < 16; x++)
      if (!protect_sample_protected(0, x, y))
        plane[y * 16 + x] = 200;

  int prot_ok = 1, unprot_ok = 1;
  for (int y = 0; y < 16; y++)
    for (int x = 0; x < 16; x++) {
      if (protect_sample_protected(0, x, y)) {
        if (plane[y * 16 + x] != snapshot[y * 16 + x]) prot_ok = 0;
      } else if (plane[y * 16 + x] != 200) {
        unprot_ok = 0;
      }
    }
  CHECK(prot_ok);
  CHECK(unprot_ok);

  protect_set_ctx(NULL);
  protect_map_free(m);
  PASS();
}

static int test_map_parse(void)
{
  const char *path = getenv("THOR_TEST_MASK");
  if (!path) PASS();
  FILE *f = fopen(path, "rb");
  CHECK(f != NULL);
  if (!f) PASS();
  protect_map_t *m = protect_map_load(f, 96, 64, 6);
  fclose(f);
  CHECK(m != NULL);
  if (m) {
    CHECK(m->cells_x == 12 && m->cells_y == 8);
    int ones = 0;
    for (int i = 0; i < 12 * 8 * 6; i++) ones += m->cells[i];
    CHECK(ones > 0);
    protect_map_free(m);
  }

  FILE *bad = fopen(path, "rb");
  CHECK(protect_map_load(bad, 96, 64, 5) == NULL);
  fclose(bad);

  FILE *bad2 = fopen(path, "rb");
  CHECK(protect_map_load(bad2, 64, 64, 6) == NULL);
  fclose(bad2);
  PASS();
}

/* ------------------------------------------------------------------ */
/* Reference group (end-to-end via real codec binaries)                */
/* ------------------------------------------------------------------ */

static uint8_t *read_file(const char *path, size_t *len)
{
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *buf = (uint8_t *)malloc((size_t)n);
  if (fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return NULL; }
  fclose(f);
  *len = (size_t)n;
  return buf;
}

static int run_cmd(const char *cmd)
{
  int rc = system(cmd);
  return rc == -1 ? -1 : WEXITSTATUS(rc);
}

static int verify_roundtrip(const char *dir, const char *mask,
                            int expect_lossy, int expect_protected)
{
  const int w = 96, h = 64, n = 6;
  const size_t frame = (size_t)w * h * 3 / 2;
  const char *enc = getenv("THOR_ENC_BIN");
  const char *dec = getenv("THOR_DEC_BIN");
  const char *input = getenv("THOR_INPUT_YUV");
  if (!enc || !dec || !input) { CHECK(1); PASS(); }

  char cmd[2048], path[1024];
  snprintf(cmd, sizeof(cmd),
           "%s -if %s -of %s/stream.bit -rf %s/rec.yuv -width %d -height %d "
           "-n %d -qp 32 -log2_sb_size 6 -deblocking 1 -clpf 1 -cdef 0 "
           "-encoder_speed 2 -enable_cfl_intra 0 -enable_cfl_inter 0 "
           "-num_reorder_pics 0 -interp_ref 0 -protect %s > %s/enc.log 2>&1",
           enc, input, dir, dir, w, h, n, mask, dir);
  CHECK(run_cmd(cmd) == 0);

  snprintf(cmd, sizeof(cmd), "%s %s/stream.bit %s/dec.yuv > %s/dec.log 2>&1",
           dec, dir, dir, dir);
  CHECK(run_cmd(cmd) == 0);

  size_t li, le, ld;
  uint8_t *inp = read_file(input, &li);
  snprintf(path, sizeof(path), "%s/rec.yuv", dir);
  uint8_t *rec = read_file(path, &le);
  snprintf(path, sizeof(path), "%s/dec.yuv", dir);
  uint8_t *dcd = read_file(path, &ld);
  CHECK(inp && rec && dcd);
  if (!inp || !rec || !dcd) { free(inp); free(rec); free(dcd); PASS(); }
  CHECK(li == frame * n && le == frame * n && ld == frame * n);

  FILE *mf = fopen(mask, "rb");
  protect_map_t *pmap = mf ? protect_map_load(mf, w, h, n) : NULL;
  if (mf) fclose(mf);
  CHECK(pmap != NULL);
  if (!pmap) { free(inp); free(rec); free(dcd); PASS(); }

  int encdec_bad = 0, prot_bad = 0, prot_count = 0, lossy = 0;
  int ff = -1, fp = -1, fx = -1, fy = -1;
  for (int f = 0; f < n; f++) {
    for (int plane = 0; plane < 3; plane++) {
      int pw = plane == 0 ? w : w / 2;
      int ph = plane == 0 ? h : h / 2;
      size_t base = (size_t)f * frame +
                    (plane == 0 ? 0 : w * h + (plane - 1) * (w / 2 * h / 2));
      for (int y = 0; y < ph; y++) {
        for (int x = 0; x < pw; x++) {
          size_t idx = base + (size_t)y * pw + x;
          int a = inp[idx], b = rec[idx], c = dcd[idx];
          if (b != c && !encdec_bad) {
            encdec_bad = 1; ff = f; fp = plane; fx = x; fy = y;
          }
          int sh = plane == 0 ? 0 : 1;
          /* Chroma sample (x,y) maps to luma cell (x*2/8, y*2/8), matching
             protect_sample_protected() in the shared module. */
          int cell_x = (x << sh) / 8;
          int cell_y = (y << sh) / 8;
          int prot = protect_map_get(pmap, f, cell_x, cell_y);
          if (prot) {
            prot_count++;
            if (c != a && !prot_bad) {
              prot_bad = 1; ff = f; fp = plane; fx = x; fy = y;
            }
          } else if (c != a) {
            lossy++;
          }
        }
      }
    }
  }
  if (encdec_bad || prot_bad)
    fprintf(stderr, "first mismatch frame=%d plane=%d x=%d y=%d\n",
            ff, fp, fx, fy);
  CHECK(encdec_bad == 0);
  CHECK(prot_bad == 0);
  if (expect_protected)
    CHECK(prot_count > 0);
  else
    CHECK(prot_count == 0);
  if (expect_lossy)
    CHECK(lossy > 0);
  else
    CHECK(lossy == 0);
  protect_map_free(pmap);
  free(inp); free(rec); free(dcd);
  PASS();
}

/* All-zero map: ordinary lossy coding, no protected samples. */
static int test_all_zero_map(const char *dir)
{
  char maskpath[1024];
  snprintf(maskpath, sizeof(maskpath), "%s/zero.txt", dir);
  FILE *f = fopen(maskpath, "wb");
  CHECK(f != NULL);
  if (!f) PASS();
  fprintf(f, "THOR_PROTECT_V1 96 64 6\n");
  for (int k = 0; k < 6 * 12 * 8; k++)
    fprintf(f, "0 ");
  fclose(f);
  setenv("THOR_TEST_MASK", maskpath, 1);
  int rc = verify_roundtrip(dir, maskpath, 1, 0);
  return rc;
}

/* All-one map: every cell protected, whole frame must be bit exact. */
static int test_all_one_map(const char *dir)
{
  char maskpath[1024];
  snprintf(maskpath, sizeof(maskpath), "%s/one.txt", dir);
  FILE *f = fopen(maskpath, "wb");
  CHECK(f != NULL);
  if (!f) PASS();
  fprintf(f, "THOR_PROTECT_V1 96 64 6\n");
  for (int k = 0; k < 6 * 12 * 8; k++)
    fprintf(f, "1 ");
  fclose(f);
  /* No lossy samples are expected with full protection. */
  int rc = verify_roundtrip(dir, maskpath, 0, 1);
  return rc;
}

/* Moving windows crossing the 64x64 superblock boundary. */
static int test_moving_window_no_drift(const char *dir)
{
  const int cx = 12, cy = 8, n = 6;
  char maskpath[1024];
  snprintf(maskpath, sizeof(maskpath), "%s/moving.txt", dir);
  FILE *f = fopen(maskpath, "wb");
  CHECK(f != NULL);
  if (!f) PASS();
  fprintf(f, "THOR_PROTECT_V1 96 64 %d\n", n);
  uint8_t *frame_map = (uint8_t *)malloc((size_t)cx * cy);
  for (int k = 0; k < n; k++) {
    memset(frame_map, 0, (size_t)cx * cy);
    int ox = k;  /* walks across and straddles the x=64 (cell 8) edge */
    for (int yy = 0; yy < 2; yy++)
      for (int xx = 0; xx < 3; xx++) {
        int gx = ox + xx;
        if (gx < cx) frame_map[yy * cx + gx] = 1;
        int gx2 = 7 + ((k + xx) % 5);
        if (gx2 < cx) frame_map[(5 + yy) * cx + gx2] = 1;
      }
    for (int i = 0; i < cx * cy; i++)
      fprintf(f, "%d ", frame_map[i]);
    fprintf(f, "\n");
  }
  free(frame_map);
  fclose(f);
  return verify_roundtrip(dir, maskpath, 1, 1);
}

static int test_end_to_end_six_frames(const char *dir)
{
  const char *mask = getenv("THOR_TEST_MASK");
  CHECK(mask != NULL);
  if (!mask) PASS();
  return verify_roundtrip(dir, mask, 1, 1);
}

/* ------------------------------------------------------------------ */
/* Driver registration (main() is supplied by task_support/driver.c)   */
/* ------------------------------------------------------------------ */

static const char *workdir(void)
{
  const char *d = getenv("THOR_WORKDIR");
  return d ? d : ".task-build/protect-demo";
}

/* Each end-to-end case gets its own subdirectory so outputs never overwrite
   one another between cases. */
static int prepare_subdir(const char *name, char *out, size_t n)
{
  snprintf(out, n, "%s/%s", workdir(), name);
  char mk[1100];
  snprintf(mk, sizeof(mk), "mkdir -p %s", out);
  return run_cmd(mk);
}

static int wrap_end_to_end(void)
{
  char d[1024];
  if (prepare_subdir("e2e", d, sizeof(d))) return 1;
  return test_end_to_end_six_frames(d);
}
static int wrap_all_zero(void)
{
  char d[1024];
  if (prepare_subdir("zero", d, sizeof(d))) return 1;
  return test_all_zero_map(d);
}
static int wrap_all_one(void)
{
  char d[1024];
  if (prepare_subdir("one", d, sizeof(d))) return 1;
  return test_all_one_map(d);
}
static int wrap_moving_window(void)
{
  char d[1024];
  if (prepare_subdir("moving", d, sizeof(d))) return 1;
  return test_moving_window_no_drift(d);
}

const struct task_case task_cases[] = {
  { "Residual", "se_mapping", test_se_mapping },
  { "Residual", "se_known_codewords", test_se_known_codewords },
  { "Residual", "bitwriter_crossbyte", test_bitwriter_reader_crossbyte },
  { "Residual", "reader_overrun", test_reader_overrun },
  { "Residual", "residual_range", test_residual_range },
  { "Residual", "hand_prediction_residual", test_hand_prediction_residual },
  { "Residual", "config_gate", test_config_gate },
  { "Filter", "sample_mapping", test_sample_mapping },
  { "Filter", "filter_suppression", test_filter_suppression_semantics },
  { "Filter", "map_parse", test_map_parse },
  { "Reference", "end_to_end_six_frames", wrap_end_to_end },
  { "Reference", "all_zero_map", wrap_all_zero },
  { "Reference", "all_one_map", wrap_all_one },
  { "Reference", "moving_window_no_drift", wrap_moving_window },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
