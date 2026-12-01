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
 * Shared protection logic: map parsing, per-plane protection queries,
 * configuration gating and the signed Exp-Golomb/residual coding used by the
 * THOR_PROTECT_V1 protected 8x8 leaf syntax.
 */

#include <stdlib.h>
#include <string.h>

#include "protect.h"

/* ------------------------------------------------------------------ */
/* Map loading                                                         */
/* ------------------------------------------------------------------ */

protect_map_t *protect_map_load(FILE *f, int width, int height, int frames)
{
  char tag[64];
  int w, h, n;
  long total;
  protect_map_t *map;

  if (!f || width <= 0 || height <= 0 || frames <= 0)
    return NULL;
  if (width % PROTECT_CELL_SIZE || height % PROTECT_CELL_SIZE) {
    fprintf(stderr, "protect: width/height must be multiples of 8\n");
    return NULL;
  }
  if (fscanf(f, "%63s %d %d %d", tag, &w, &h, &n) != 4) {
    fprintf(stderr, "protect: malformed map header\n");
    return NULL;
  }
  if (strcmp(tag, PROTECT_TAG) || w != width || h != height || n != frames ||
      n <= 0) {
    fprintf(stderr, "protect: map header does not match sequence "
            "(tag=%s %dx%d frames=%d, expected %dx%d frames=%d)\n",
            tag, w, h, n, width, height, frames);
    return NULL;
  }

  map = (protect_map_t *)calloc(1, sizeof(*map));
  if (!map)
    return NULL;
  map->width = width;
  map->height = height;
  map->frames = n;
  map->cells_x = width / PROTECT_CELL_SIZE;
  map->cells_y = height / PROTECT_CELL_SIZE;
  total = (long)map->cells_x * map->cells_y * n;
  map->cells = (uint8_t *)malloc((size_t)total);
  if (!map->cells) {
    free(map);
    return NULL;
  }

  for (long i = 0; i < total; i++) {
    int v;
    if (fscanf(f, "%d", &v) != 1 || (v != 0 && v != 1)) {
      fprintf(stderr, "protect: bad or missing map entry at index %ld\n", i);
      free(map->cells);
      free(map);
      return NULL;
    }
    map->cells[i] = (uint8_t)v;
  }

  int ch;
  do {
    ch = fgetc(f);
  } while (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' ||
           ch == '\v' || ch == '\f');
  if (ch != EOF) {
    fprintf(stderr, "protect: trailing data after map\n");
    free(map->cells);
    free(map);
    return NULL;
  }
  return map;
}

void protect_map_free(protect_map_t *map)
{
  if (!map)
    return;
  free(map->cells);
  free(map);
}

/* ------------------------------------------------------------------ */
/* Per-frame context                                                   */
/* ------------------------------------------------------------------ */

static protect_ctx_t the_ctx;
static int ctx_active;

void protect_set_ctx(const protect_ctx_t *ctx)
{
  if (ctx) {
    the_ctx = *ctx;
    ctx_active = 1;
  } else {
    ctx_active = 0;
    memset(&the_ctx, 0, sizeof(the_ctx));
  }
}

const protect_ctx_t *protect_get_ctx(void)
{
  return ctx_active ? &the_ctx : NULL;
}

int protect_active(void)
{
  return ctx_active && the_ctx.map != NULL;
}

int protect_region_any(int x, int y, int size)
{
  if (!protect_active() || size <= 0)
    return 0;
  const protect_map_t *map = the_ctx.map;
  int cx0 = x / PROTECT_CELL_SIZE;
  int cy0 = y / PROTECT_CELL_SIZE;
  int cx1 = (x + size - 1) / PROTECT_CELL_SIZE;
  int cy1 = (y + size - 1) / PROTECT_CELL_SIZE;
  if (cx0 < 0) cx0 = 0;
  if (cy0 < 0) cy0 = 0;
  if (cx1 >= map->cells_x) cx1 = map->cells_x - 1;
  if (cy1 >= map->cells_y) cy1 = map->cells_y - 1;
  for (int cy = cy0; cy <= cy1; cy++)
    for (int cx = cx0; cx <= cx1; cx++)
      if (protect_map_get(map, the_ctx.frame, cx, cy))
        return 1;
  return 0;
}

int protect_cell_protected(int cell_x, int cell_y)
{
  if (!protect_active())
    return 0;
  const protect_map_t *map = the_ctx.map;
  if (cell_x < 0 || cell_y < 0 ||
      cell_x >= map->cells_x || cell_y >= map->cells_y)
    return 0;
  return protect_map_get(map, the_ctx.frame, cell_x, cell_y);
}

int protect_sample_protected(int plane, int x, int y)
{
  if (!protect_active())
    return 0;
  int shift = (plane != 0) ? the_ctx.chroma_shift : 0;
  int lx = x << shift;
  int ly = y << shift;
  return protect_cell_protected(lx / PROTECT_CELL_SIZE,
                                ly / PROTECT_CELL_SIZE);
}

/* ------------------------------------------------------------------ */
/* Configuration gate                                                  */
/* ------------------------------------------------------------------ */

int protect_config_supported(int bitdepth, int input_bitdepth, int subsample,
                             int width, int height, int qp,
                             int num_reorder_pics, int interp_ref,
                             int cfl_intra, int cfl_inter,
                             int enable_pb_split, int enable_tb_split,
                             int cdef, int rate_control,
                             char *reason, size_t reason_size)
{
  const char *r = NULL;
  if (bitdepth != 8 || input_bitdepth != 8)
    r = "only 8-bit internal and input bitdepth is supported";
  else if (subsample != 420)
    r = "only I420 chroma sampling is supported";
  else if (width % 8 || height % 8)
    r = "width and height must be multiples of 8";
  else if (qp < 17 || qp > 51)
    r = "QP must be in the fixed range 17..51";
  else if (num_reorder_pics != 0)
    r = "picture reordering is not supported with protection";
  else if (interp_ref != 0)
    r = "interpolated references are not supported with protection";
  else if (cfl_intra || cfl_inter)
    r = "CFL must be disabled with protection";
  else if (enable_pb_split || enable_tb_split)
    r = "PB/TB splitting must be disabled with protection";
  else if (cdef)
    r = "CDEF must be disabled with protection";
  else if (rate_control)
    r = "rate control and per-block QP changes are not supported";
  if (r && reason && reason_size)
    snprintf(reason, reason_size, "%s", r);
  return r != 0;
}

/* ------------------------------------------------------------------ */
/* Signed Exp-Golomb                                                   */
/* ------------------------------------------------------------------ */

unsigned protect_se_map(int r)
{
  return r > 0 ? (unsigned)(2 * r - 1) : (unsigned)(-2 * r);
}

int protect_se_unmap(unsigned u, int *ok)
{
  if (ok)
    *ok = 1;
  return (u & 1u) ? (int)((u + 1) / 2) : -(int)(u / 2);
}

unsigned protect_se_bits(int r)
{
  unsigned up1 = protect_se_map(r) + 1;
  unsigned len = 1;
  while ((1u << len) <= up1 && len < 31)
    len++;
  return 2 * len - 1;
}

void protect_se_put(protect_put_fn put, void *ctx, int r)
{
  unsigned up1 = protect_se_map(r) + 1;
  unsigned len = 1;
  while ((1u << len) <= up1 && len < 31)
    len++;
  for (unsigned i = 0; i < len - 1; i++)
    put(ctx, 1, 0);
  put(ctx, (int)len, up1);
}

int protect_se_get(protect_get_fn get, void *ctx, int *ok)
{
  int local_ok = 1;
  unsigned zeros = 0;
  /* At most 31 leading zero bits: keeps malformed streams bounded. */
  while (zeros < 31) {
    unsigned bit = get(ctx, 1, &local_ok);
    if (!local_ok) {
      if (ok) *ok = 0;
      return 0;
    }
    if (bit)
      break;
    zeros++;
  }
  if (zeros >= 31) {
    if (ok) *ok = 0;
    return 0;
  }
  unsigned len = zeros + 1;
  unsigned rest = 0;
  if (len > 1) {
    rest = get(ctx, (int)(len - 1), &local_ok);
    if (!local_ok) {
      if (ok) *ok = 0;
      return 0;
    }
  }
  unsigned up1 = (1u << zeros) | rest;  /* binary of u+1 */
  if (up1 == 0) {
    if (ok) *ok = 0;
    return 0;
  }
  if (ok) *ok = 1;
  return protect_se_unmap(up1 - 1, &local_ok);
}

int protect_residual_valid(int r)
{
  return r >= PROTECT_RES_MIN && r <= PROTECT_RES_MAX;
}

int protect_recon_valid(int pred, int r)
{
  int v = pred + r;
  return pred >= 0 && pred <= 255 && v >= 0 && v <= 255 &&
         protect_residual_valid(r);
}

/* ------------------------------------------------------------------ */
/* Independent bit writer                                              */
/* ------------------------------------------------------------------ */

struct protect_bitwriter {
  uint8_t *data;
  size_t capacity;
  size_t bitpos;
};

protect_bitwriter_t *protect_bw_new(void)
{
  protect_bitwriter_t *w = (protect_bitwriter_t *)calloc(1, sizeof(*w));
  if (!w)
    return NULL;
  w->capacity = 256;
  w->data = (uint8_t *)calloc(1, w->capacity);
  if (!w->data) {
    free(w);
    return NULL;
  }
  return w;
}

void protect_bw_reset(protect_bitwriter_t *w)
{
  if (w) {
    memset(w->data, 0, w->capacity);
    w->bitpos = 0;
  }
}

void protect_bw_put(void *ctx, int num_bits, unsigned value)
{
  protect_bitwriter_t *w = (protect_bitwriter_t *)ctx;
  if (!w || num_bits <= 0)
    return;
  size_t need_bytes = (w->bitpos + (size_t)num_bits + 7) / 8;
  if (need_bytes > w->capacity) {
    size_t cap = w->capacity;
    while (cap < need_bytes)
      cap *= 2;
    uint8_t *nd = (uint8_t *)realloc(w->data, cap);
    if (!nd)
      return;
    memset(nd + w->capacity, 0, cap - w->capacity);
    w->data = nd;
    w->capacity = cap;
  }
  for (int b = num_bits - 1; b >= 0; b--) {
    unsigned bit = (value >> b) & 1u;
    if (bit)
      w->data[w->bitpos / 8] |= (uint8_t)(1u << (7 - (w->bitpos % 8)));
    w->bitpos++;
  }
}

size_t protect_bw_byte_count(const protect_bitwriter_t *w)
{
  return w ? (w->bitpos + 7) / 8 : 0;
}

const uint8_t *protect_bw_data(protect_bitwriter_t *w)
{
  return w ? w->data : NULL;
}

void protect_bw_free(protect_bitwriter_t *w)
{
  if (!w)
    return;
  free(w->data);
  free(w);
}

/* ------------------------------------------------------------------ */
/* Independent bit reader                                              */
/* ------------------------------------------------------------------ */

struct protect_bitreader {
  const uint8_t *data;
  size_t num_bytes;
  size_t bitpos;
  int error;
};

protect_bitreader_t *protect_br_new(const uint8_t *data, size_t num_bytes)
{
  protect_bitreader_t *r = (protect_bitreader_t *)calloc(1, sizeof(*r));
  if (!r)
    return NULL;
  r->data = data;
  r->num_bytes = num_bytes;
  return r;
}

unsigned protect_br_get(void *ctx, int num_bits, int *ok)
{
  protect_bitreader_t *r = (protect_bitreader_t *)ctx;
  unsigned value = 0;
  if (ok)
    *ok = 1;
  if (!r || num_bits <= 0 || num_bits > 32) {
    if (r) r->error = 1;
    if (ok) *ok = 0;
    return 0;
  }
  for (int b = 0; b < num_bits; b++) {
    size_t pos = r->bitpos++;
    if (pos / 8 >= r->num_bytes) {
      r->error = 1;
      if (ok) *ok = 0;
      return 0;  /* Never synthesize bits past the packet end. */
    }
    unsigned bit = (r->data[pos / 8] >> (7 - (pos % 8))) & 1u;
    value = (value << 1) | bit;
  }
  return value;
}

int protect_br_error(const protect_bitreader_t *r)
{
  return r ? r->error : 1;
}

void protect_br_free(protect_bitreader_t *r)
{
  free(r);
}

unsigned protect_intra_overhead_bits(void)
{
  return 1 + 4;
}

unsigned protect_inter_overhead_bits(void)
{
  return 1 + 2 + protect_se_bits(0) * 2;
}

void protect_map_write_bits(const protect_map_t *map, int frame,
                            protect_put_fn put, void *ctx)
{
  size_t count = (size_t)map->cells_x * map->cells_y;
  const uint8_t *row = map->cells + (size_t)frame * count;
  for (size_t i = 0; i < count; i++)
    put(ctx, 1, row[i] & 1u);
}

int protect_map_read_bits(protect_map_t *map, int frame,
                          protect_get_fn get, void *ctx)
{
  int ok = 1;
  size_t count = (size_t)map->cells_x * map->cells_y;
  uint8_t *row = map->cells + (size_t)frame * count;
  for (size_t i = 0; i < count; i++) {
    unsigned bit = get(ctx, 1, &ok);
    if (!ok)
      return -1;
    row[i] = (uint8_t)(bit & 1u);
  }
  return 0;
}
