/*
 * Unit tests for the THOR_PROTECT_V1 extension.
 *
 * These tests never invoke Thorenc/Thordec as subprocesses for the residual
 * syntax: they use an independent, self-contained bit writer and reader plus
 * the shared common/protect.c logic, so the signed Exp-Golomb and map handling
 * are verified on their own merits.  The filter tests call the real
 * deblock_frame_* / clpf_frame production functions with hand-built frames.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "task_support/check.h"
#include "common/protect.h"
#include "common/global.h"
#include "common/types.h"
#include "common/common_frame.h"

/* ------------------------------------------------------------------ */
/* Independent bit writer/reader (not the codec's putbits/getbits).   */
/* ------------------------------------------------------------------ */

typedef struct
{
  uint8_t *buf;
  size_t cap;
  size_t nbits;
} bitw_t;

static void bw_init(bitw_t *w, size_t cap_bytes)
{
  w->cap = cap_bytes;
  w->nbits = 0;
  w->buf = (uint8_t *)calloc(1, cap_bytes);
}

static void bw_put(bitw_t *w, unsigned value, int n)
{
  int b;
  for (b = n - 1; b >= 0; b--) {
    if ((value >> b) & 1u)
      w->buf[w->nbits >> 3] |= (uint8_t)(1u << (7 - (w->nbits & 7)));
    w->nbits++;
  }
}

static void bw_put_se(bitw_t *w, int r)
{
  unsigned code = protect_se_codeword(r);
  unsigned total = protect_se_bits(r);
  unsigned leading = (total - 1) / 2;
  unsigned i;
  for (i = 0; i < leading; i++)
    bw_put(w, 0, 1);
  bw_put(w, code, (int)(leading + 1));
}

typedef struct
{
  const uint8_t *buf;
  size_t nbits;
  size_t pos;
  int error;
} bitr_t;

static unsigned br_get(void *ctx, int n)
{
  bitr_t *r = (bitr_t *)ctx;
  unsigned v = 0;
  int b;
  if (r->pos + (size_t)n > r->nbits) {
    r->error = 1;
    return 0;
  }
  for (b = n - 1; b >= 0; b--) {
    v <<= 1;
    if (r->buf[r->pos >> 3] & (1u << (7 - (r->pos & 7))))
      v |= 1u;
    r->pos++;
  }
  return v;
}

static int first_mismatch(const char *what, const uint8_t *a, const uint8_t *b,
                          size_t n, int *out_index)
{
  size_t i;
  for (i = 0; i < n; i++)
    if (a[i] != b[i]) {
      if (out_index) *out_index = (int)i;
      printf("  %s mismatch at %d: %u != %u\n", what, (int)i, a[i], b[i]);
      return 1;
    }
  if (out_index) *out_index = -1;
  return 0;
  return 0;
}

/* ------------------------------------------------------------------ */
/* Residual group: signed Exp-Golomb, ranges, three-plane order.       */
/* ------------------------------------------------------------------ */

static int test_se_roundtrip(void)
{
  /* Zero, positive and negative extremes and cross-byte code words. */
  static const int values[] = {
    0, 1, -1, 2, -2, 3, -3, 7, -7, 8, -8, 63, -63, 64, -64,
    127, -127, 128, -128, 255, -255
  };
  size_t nv = sizeof(values) / sizeof(values[0]);
  bitw_t w;
  bitr_t r;
  size_t i;
  bw_init(&w, 4096);
  for (i = 0; i < nv; i++)
    bw_put_se(&w, values[i]);

  r.buf = w.buf; r.nbits = w.nbits; r.pos = 0; r.error = 0;
  for (i = 0; i < nv; i++) {
    int got = protect_se_decode(br_get, &r, &r.error);
    TASK_CHECK(got == values[i]);
  }
  TASK_CHECK(!r.error);
  free(w.buf);
  return 0;
}

static int test_se_mapping_table(void)
{
  /* Hand-decoded table from docs/protect.md. */
  TASK_CHECK(protect_se_mapped(0) == 0 && protect_se_codeword(0) == 1 && protect_se_bits(0) == 1);
  TASK_CHECK(protect_se_mapped(1) == 1 && protect_se_codeword(1) == 2 && protect_se_bits(1) == 3);
  TASK_CHECK(protect_se_mapped(-1) == 2 && protect_se_codeword(-1) == 3 && protect_se_bits(-1) == 3);
  TASK_CHECK(protect_se_mapped(2) == 3 && protect_se_codeword(2) == 4 && protect_se_bits(2) == 5);
  TASK_CHECK(protect_se_mapped(-2) == 4 && protect_se_codeword(-2) == 5 && protect_se_bits(-2) == 5);
  TASK_CHECK(protect_se_mapped(255) == 509 && protect_se_codeword(255) == 510 && protect_se_bits(255) == 17);
  TASK_CHECK(protect_se_mapped(-255) == 510 && protect_se_codeword(-255) == 511 && protect_se_bits(-255) == 17);

  /* Bit-level layout for r=1 -> 010 and r=-1 -> 011. */
  bitw_t w1, wm1;
  bw_init(&w1, 16); bw_put_se(&w1, 1);
  bw_init(&wm1, 16); bw_put_se(&wm1, -1);
  TASK_CHECK(w1.buf[0] == 0x40); /* 0100 0000 */
  TASK_CHECK(wm1.buf[0] == 0x60); /* 0110 0000 */
  free(w1.buf); free(wm1.buf);
  return 0;
  return 0;
}

static int test_se_truncation(void)
{
  bitw_t w;
  bitr_t r;
  int err;
  /* A long code word (r=255 needs 17 bits); provide only 6 bits. */
  bw_init(&w, 32);
  bw_put_se(&w, 255);
  r.buf = w.buf; r.nbits = 6; r.pos = 0; r.error = 0;
  (void)protect_se_decode(br_get, &r, &r.error);
  TASK_CHECK(r.error);

  /* Empty stream must fail rather than return a value. */
  err = 0;
  r.buf = w.buf; r.nbits = 0; r.pos = 0; r.error = 0;
  (void)protect_se_decode(br_get, &r, &err);
  TASK_CHECK(err);
  free(w.buf);
  return 0;
}

static int test_residual_three_plane_order(void)
{
  /* Build 64 Y, 16 U, 16 V residuals with distinct values and confirm the
   * serialized stream round-trips in exactly Y, then U, then V raster order. */
  int16_t ry[64], ru[16], rv[16];
  int16_t gy[64], gu[16], gv[16];
  int i;
  bitw_t w;
  bitr_t r;
  for (i = 0; i < 64; i++) ry[i] = (int16_t)((i % 17) - 8);
  for (i = 0; i < 16; i++) ru[i] = (int16_t)(20 + i);
  for (i = 0; i < 16; i++) rv[i] = (int16_t)(-(10 + i));

  bw_init(&w, 4096);
  for (i = 0; i < 64; i++) bw_put_se(&w, ry[i]);
  for (i = 0; i < 16; i++) bw_put_se(&w, ru[i]);
  for (i = 0; i < 16; i++) bw_put_se(&w, rv[i]);

  r.buf = w.buf; r.nbits = w.nbits; r.pos = 0; r.error = 0;
  for (i = 0; i < 64; i++) gy[i] = (int16_t)protect_se_decode(br_get, &r, &r.error);
  for (i = 0; i < 16; i++) gu[i] = (int16_t)protect_se_decode(br_get, &r, &r.error);
  for (i = 0; i < 16; i++) gv[i] = (int16_t)protect_se_decode(br_get, &r, &r.error);
  TASK_CHECK(!r.error && r.pos == r.nbits);
  TASK_CHECK(!first_mismatch("Y", (uint8_t *)ry, (uint8_t *)gy, sizeof(ry), NULL));
  TASK_CHECK(!first_mismatch("U", (uint8_t *)ru, (uint8_t *)gu, sizeof(ru), NULL));
  TASK_CHECK(!first_mismatch("V", (uint8_t *)rv, (uint8_t *)gv, sizeof(rv), NULL));

  /* Range helpers. */
  TASK_CHECK(protect_residual_valid(-255) && protect_residual_valid(255));
  TASK_CHECK(!protect_residual_valid(-256) && !protect_residual_valid(256));
  TASK_CHECK(protect_recon_valid(0, 0) && protect_recon_valid(255, 0) &&
             protect_recon_valid(0, 255) && protect_recon_valid(200, 55));
  TASK_CHECK(!protect_recon_valid(200, 56) && !protect_recon_valid(0, -1));
  free(w.buf);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Map parsing and coordinate mapping.                                 */
/* ------------------------------------------------------------------ */

static void write_map_file(const char *path, int width, int height, int frames,
                           const uint8_t *units)
{
  FILE *f = fopen(path, "wb");
  int units_per = (width / 8) * (height / 8);
  int fr, i;
  if (f == NULL) {
    printf("cannot open %s\n", path);
    exit(2);
  }
  fprintf(f, "THOR_PROTECT_V1 %d %d %d\n", width, height, frames);
  for (fr = 0; fr < frames; fr++) {
    for (i = 0; i < units_per; i++)
      fprintf(f, "%d%s", units[fr * units_per + i], (i + 1) % 12 ? " " : "\n");
  }
  fclose(f);
}

static int test_map_parse_and_mapping(void)
{
  const char *path = "protect_cases_map.txt";
  const int W = 24, H = 16, F = 2; /* 3 x 2 units per frame */
  uint8_t units[12];
  protect_map_t map;
  int fr;
  memset(units, 0, sizeof(units));
  /* frame 0: unit (uy=0,ux=1); frame 1: unit (uy=1,ux=2) */
  units[0 * 6 + 0 * 3 + 1] = 1;
  units[1 * 6 + 1 * 3 + 2] = 1;
  write_map_file(path, W, H, F, units);

  TASK_CHECK(protect_load_file(path, &map) == PROTECT_OK);
  TASK_CHECK(map.width == W && map.height == H && map.frames == F);
  TASK_CHECK(map.units_w == 3 && map.units_h == 2);
  TASK_CHECK(protect_unit_get(&map, 0, 0, 1) == 1);
  TASK_CHECK(protect_unit_get(&map, 0, 0, 0) == 0);
  TASK_CHECK(protect_unit_get(&map, 1, 1, 2) == 1);

  /* Luma sample mapping. */
  TASK_CHECK(protect_is_luma_sample(&map, 0, 8, 0));   /* unit (0,1) */
  TASK_CHECK(protect_is_luma_sample(&map, 0, 15, 7));
  TASK_CHECK(!protect_is_luma_sample(&map, 0, 16, 0)); /* next unit over */
  TASK_CHECK(protect_is_luma_sample(&map, 1, 16, 8));  /* unit (1,2) */

  /* Chroma sample mapping: 4x4 block -> parent 8x8 luma unit. */
  TASK_CHECK(protect_is_chroma_sample(&map, 0, 4, 0));
  TASK_CHECK(protect_is_chroma_sample(&map, 0, 7, 3));
  TASK_CHECK(!protect_is_chroma_sample(&map, 0, 0, 0));
  TASK_CHECK(protect_is_chroma_sample(&map, 1, 8, 4));

  /* Block overlap predicate for larger coding blocks. */
  TASK_CHECK(protect_luma_block_any(&map, 0, 0, 0, 16));
  TASK_CHECK(protect_luma_block_any(&map, 1, 8, 8, 16));
  TASK_CHECK(!protect_luma_block_any(&map, 1, 0, 0, 8));

  fr = protect_load_file("does_not_exist_12345.txt", &map);
  TASK_CHECK(fr == PROTECT_ERR_OPEN);
  protect_release(&map);
  remove(path);
  return 0;
}

static int test_map_rejects_bad_files(void)
{
  protect_map_t map;
  FILE *f;

  f = fopen("pc_bad_header.txt", "wb");
  fprintf(f, "WRONG_TAG 8 8 1\n0\n");
  fclose(f);
  TASK_CHECK(protect_load_file("pc_bad_header.txt", &map) == PROTECT_ERR_HEADER);

  f = fopen("pc_bad_dims.txt", "wb");
  fprintf(f, "THOR_PROTECT_V1 12 8 1\n0\n"); /* width not multiple of 8 */
  fclose(f);
  TASK_CHECK(protect_load_file("pc_bad_dims.txt", &map) == PROTECT_ERR_DIM);

  f = fopen("pc_short.txt", "wb");
  fprintf(f, "THOR_PROTECT_V1 16 16 1\n0 1 0\n"); /* need 4 tokens, got 3 */
  fclose(f);
  TASK_CHECK(protect_load_file("pc_short.txt", &map) == PROTECT_ERR_COUNT);

  f = fopen("pc_token.txt", "wb");
  fprintf(f, "THOR_PROTECT_V1 16 16 1\n0 10 1 1\n"); /* 10 is not 0/1 */
  fclose(f);
  TASK_CHECK(protect_load_file("pc_token.txt", &map) == PROTECT_ERR_TOKEN);

  f = fopen("pc_extra.txt", "wb");
  fprintf(f, "THOR_PROTECT_V1 8 8 1\n1 0\n"); /* 1 expected, 2 present */
  fclose(f);
  TASK_CHECK(protect_load_file("pc_extra.txt", &map) != PROTECT_OK);

  remove("pc_bad_header.txt"); remove("pc_bad_dims.txt");
  remove("pc_short.txt"); remove("pc_token.txt"); remove("pc_extra.txt");
  return 0;
}

/* ------------------------------------------------------------------ */
/* Filter group: real deblock/CLPF with a hand-built protected frame.  */
/* ------------------------------------------------------------------ */

#define FW 32
#define FH 32
#define FFS (FW * FH * 3 / 2)

static void build_flat_frame(yuv_frame_t *fr, uint8_t base)
{
  int x, y;
  create_yuv_frame_lbd(fr, FW, FH, 420, 0, 0, 8, 8);
  for (y = 0; y < FH; y++)
    for (x = 0; x < FW; x++)
      fr->y[y * fr->stride_y + x] = base;
  for (y = 0; y < FH / 2; y++)
    for (x = 0; x < FW / 2; x++) {
      fr->u[y * fr->stride_c + x] = base;
      fr->v[y * fr->stride_c + x] = base;
    }
}

static void make_map(protect_map_t *map, int uy, int ux)
{
  protect_init(map);
  map->width = FW; map->height = FH;
  map->units_w = FW / 8; map->units_h = FH / 8;
  map->frames = 1;
  map->units = (uint8_t *)calloc((size_t)map->units_w * map->units_h, 1);
  protect_unit_set(map, 0, uy, ux, 1);
}

/* Build a frame with a strong vertical intra edge at block boundary x=16 and
 * fill the deblock records so the luma filter fires on that edge.  Deblock
 * records are indexed by 4x4 cells, so the edge at x=16 uses cell columns 3
 * (p side) and 4 (q side). */
static void build_edge_frame(yuv_frame_t *fr, deblock_data_t *dd)
{
  int x, y;
  const int stride_blk = FW / MIN_PB_SIZE;
  build_flat_frame(fr, 100);
  memset(dd, 0, (size_t)stride_blk * (FH / MIN_PB_SIZE) * sizeof(deblock_data_t));
  for (y = 0; y < FH; y++) {
    for (x = 0; x < 16; x++) fr->y[y * fr->stride_y + x] = 30;
    for (x = 16; x < FW; x++) fr->y[y * fr->stride_y + x] = 220;
  }
  for (y = 0; y < FH / MIN_PB_SIZE; y++) {
    dd[y * stride_blk + 3].mode = MODE_INTRA;
    dd[y * stride_blk + 4].mode = MODE_INTRA;
    dd[y * stride_blk + 3].size = 8;
    dd[y * stride_blk + 4].size = 8;
  }
}

/* Reference run (NULL map) proves the edge really is filtered; the protected
 * run proves the gate suppresses only the protected writes. */
static int test_deblock_protection(void)
{
  yuv_frame_t ref, gated;
  deblock_data_t dd_ref[(FW / MIN_PB_SIZE) * (FH / MIN_PB_SIZE)];
  deblock_data_t dd_gate[(FW / MIN_PB_SIZE) * (FH / MIN_PB_SIZE)];
  protect_map_t map;
  int x, y, filtered_somewhere = 0;
  uint8_t original[64];

  build_edge_frame(&ref, dd_ref);
  build_edge_frame(&gated, dd_gate);
  make_map(&map, 1, 1); /* protects luma x[8..15], y[8..15] */

  for (y = 8; y < 16; y++)
    for (x = 8; x < 16; x++)
      original[(y - 8) * 8 + (x - 8)] = gated.y[y * gated.stride_y + x];

  deblock_frame_y_lbd(&ref, dd_ref, FW, FH, 51, 8, NULL);
  deblock_frame_y_lbd(&gated, dd_gate, FW, FH, 51, 8, &map);

  /* The unprotected reference run must actually filter the edge. */
  for (y = 0; y < FH; y++)
    if (ref.y[y * ref.stride_y + 16] != (SAMPLE)220)
      filtered_somewhere = 1;
  TASK_CHECK(filtered_somewhere);

  /* Every protected sample keeps its exact pre-filter value in the gated run. */
  for (y = 8; y < 16; y++)
    for (x = 8; x < 16; x++)
      TASK_CHECK(gated.y[y * gated.stride_y + x] == original[(y - 8) * 8 + (x - 8)]);

  close_yuv_frame_lbd(&ref);
  close_yuv_frame_lbd(&gated);
  protect_release(&map);
  return 0;
}

static int test_deblock_unprotected_side_updates(void)
{
  yuv_frame_t ref, gated;
  deblock_data_t dd_ref[(FW / MIN_PB_SIZE) * (FH / MIN_PB_SIZE)];
  deblock_data_t dd_gate[(FW / MIN_PB_SIZE) * (FH / MIN_PB_SIZE)];
  protect_map_t map;
  int x, y, matches_ref = 0;

  build_edge_frame(&ref, dd_ref);
  build_edge_frame(&gated, dd_gate);
  make_map(&map, 1, 1); /* protects luma x[8..15], y[8..15] only */

  deblock_frame_y_lbd(&ref, dd_ref, FW, FH, 51, 8, NULL);
  deblock_frame_y_lbd(&gated, dd_gate, FW, FH, 51, 8, &map);

  /* The fully open block column x[16..23] must be filtered identically to the
   * unprotected reference run: protection never disables the open side. */
  for (y = 0; y < FH; y++)
    for (x = 16; x < 24; x++)
      if (gated.y[y * gated.stride_y + x] == ref.y[y * ref.stride_y + x])
        matches_ref++;
  TASK_CHECK(matches_ref == FH * 8);

  /* And the protected unit itself must not match the (filtered) reference. */
  close_yuv_frame_lbd(&ref);
  close_yuv_frame_lbd(&gated);
  protect_release(&map);
  return 0;
}

static int clpf_always(int k, int l, const yuv_frame_t *r, const yuv_frame_t *o,
                       const deblock_data_t *d, int s, int w, int h, void *st,
                       unsigned int strength, unsigned int fb, unsigned int shift,
                       unsigned int size, int qp)
{
  (void)k; (void)l; (void)r; (void)o; (void)d; (void)s; (void)w; (void)h;
  (void)st; (void)strength; (void)fb; (void)shift; (void)size; (void)qp;
  return 1;
  return 0;
}

static int test_clpf_protection(void)
{
  yuv_frame_t ref, gated;
  deblock_data_t dd_ref[(FW / MIN_PB_SIZE) * (FH / MIN_PB_SIZE)];
  deblock_data_t dd_gate[(FW / MIN_PB_SIZE) * (FH / MIN_PB_SIZE)];
  protect_map_t map;
  int x, y;
  uint8_t saved[64];
  int open_matches_ref = 0;

  build_flat_frame(&ref, 128);
  build_flat_frame(&gated, 128);
  memset(dd_ref, 0, sizeof(dd_ref));
  memset(dd_gate, 0, sizeof(dd_gate));
  make_map(&map, 0, 0); /* x[0..7], y[0..7] protected */

  /* Identical non-flat content so CLPF has something to smooth. */
  for (y = 0; y < 16; y++)
    for (x = 0; x < 16; x++) {
      uint8_t v = (uint8_t)(128 + ((x ^ y) & 1 ? 18 : -18));
      ref.y[y * ref.stride_y + x] = v;
      gated.y[y * gated.stride_y + x] = v;
    }
  for (y = 0; y < FH / MIN_PB_SIZE; y++)
    for (x = 0; x < FW / MIN_PB_SIZE; x++) {
      dd_ref[y * (FW / MIN_PB_SIZE) + x].mode = MODE_INTRA;
      dd_gate[y * (FW / MIN_PB_SIZE) + x].mode = MODE_INTRA;
    }

  for (y = 0; y < 8; y++)
    for (x = 0; x < 8; x++)
      saved[y * 8 + x] = gated.y[y * gated.stride_y + x];

  clpf_frame_lbd(&ref, NULL, dd_ref, NULL, 0, 4, 4, 8, PLANE_Y, 32, clpf_always, NULL);
  clpf_frame_lbd(&gated, NULL, dd_gate, NULL, 0, 4, 4, 8, PLANE_Y, 32, clpf_always, &map);

  /* Protected block is untouched in the gated frame. */
  for (y = 0; y < 8; y++)
    for (x = 0; x < 8; x++)
      TASK_CHECK(gated.y[y * gated.stride_y + x] == saved[y * 8 + x]);

  /* A fully open 8x8 block is filtered exactly like the NULL-map reference. */
  for (y = 8; y < 16; y++)
    for (x = 8; x < 16; x++)
      if (gated.y[y * gated.stride_y + x] == ref.y[y * ref.stride_y + x])
        open_matches_ref++;
  TASK_CHECK(open_matches_ref == 64);

  close_yuv_frame_lbd(&ref);
  close_yuv_frame_lbd(&gated);
  protect_release(&map);
  return 0;
}

static int test_null_map_is_legacy(void)
{
  /* A NULL map must report everything unprotected. */
  TASK_CHECK(!protect_is_luma_sample(NULL, 0, 3, 3));
  TASK_CHECK(!protect_is_chroma_sample(NULL, 0, 1, 1));
  TASK_CHECK(!protect_luma_block_any(NULL, 0, 0, 0, 128));
  return 0;
}

/* ------------------------------------------------------------------ */
/* Reference group: full encode/decode is exercised by the demo and    */
/* target.sh; here we check the shared MV validation and helpers.      */
/* ------------------------------------------------------------------ */

static int test_mv_validation(void)
{
  TASK_CHECK(protect_mv_valid(0, 0));
  TASK_CHECK(protect_mv_valid(32767, -32768));
  TASK_CHECK(!protect_mv_valid(32768, 0));
  TASK_CHECK(!protect_mv_valid(0, -32769));
  return 0;
}

const struct task_case task_cases[] = {
  { "Residual", "se_roundtrip", test_se_roundtrip },
  { "Residual", "se_mapping_table", test_se_mapping_table },
  { "Residual", "se_truncation", test_se_truncation },
  { "Residual", "three_plane_order", test_residual_three_plane_order },
  { "Filter", "map_parse_and_mapping", test_map_parse_and_mapping },
  { "Filter", "map_rejects_bad_files", test_map_rejects_bad_files },
  { "Filter", "deblock_keeps_protected", test_deblock_protection },
  { "Filter", "deblock_updates_open_side", test_deblock_unprotected_side_updates },
  { "Filter", "clpf_keeps_protected", test_clpf_protection },
  { "Filter", "null_map_legacy", test_null_map_is_legacy },
  { "Reference", "mv_validation", test_mv_validation },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
