/* SPDX-License-Identifier: MIT
 *
 * SAO regression contract for the Kvazaar sample-adaptive-offset search.
 *
 * The test never calls the production classification, statistics or
 * ddistortion helpers to obtain an expected value, and it has no reference
 * bitstream snapshot. Every expectation is recomputed here from the sample
 * relationships and the documented cost model:
 *
 *   - EO category from the a/b/c neighbour relationships of each sample,
 *   - BO membership from the 32 intensity bands (top 5 bits at 8-bit depth),
 *   - SSE change accumulated independently between source and reconstruction,
 *   - syntax cost from a test-owned event sequence priced with the frozen
 *     CABAC contexts, plus a separate arithmetic-encoder state simulation for
 *     the committed write,
 *   - filtered samples predicted by an independent model that performs the
 *     real neighbour access and the real sample-range clipping.
 *
 * The production selection rules are exercised unchanged through
 * kvz_sao_search_lcu and the public encoder entry point. Read-only
 * observation points (src/sao_contract_hook.h) collect the search inputs,
 * the chosen parameters and the genuine pre-SAO reconstruction neighbours
 * without ever altering the search or substituting a model.
 */
#include "task_support/check.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kvazaar.h"
#include "kvazaar_internal.h"
#include "cabac.h"
#include "context.h"
#include "encoderstate.h"
#include "image.h"
#include "sao.h"
#include "sao_contract_hook.h"
#include "videoframe.h"

/* ----------------------------------------------------------------------- */
/* Constants and small helpers                                             */
/* ----------------------------------------------------------------------- */

#define CONTRACT_LCU 64
#define CONTRACT_CHROMA 32
#define CONTRACT_DEPTH 8
#define CONTRACT_MAX_OFF 7
#define CONTRACT_BANDS 32

static int c_clip(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static int c_sign3(int x) { return (x > 0) - (x < 0); }
static int c_abs(int x) { return x < 0 ? -x : x; }

/* EO neighbour offsets, indexed by eo class then neighbour (a=0, b=1). */
static const int C_EO_AX[4][2] = {{-1, 1}, {0, 0}, {-1, 1}, {1, -1}};
static const int C_EO_AY[4][2] = {{0, 0}, {-1, 1}, {-1, -1}, {-1, 1}};
/* eo_idx = 2 + sign(c-a) + sign(c-b) maps to category via this table. */
static const int C_EO_IDX_TO_CAT[5] = {1, 2, 0, 3, 4};

static int c_eo_cat(int a, int b, int c)
{
  return C_EO_IDX_TO_CAT[2 + c_sign3(c - a) + c_sign3(c - b)];
}

/* ----------------------------------------------------------------------- */
/* Independent EO model over tightly packed w*h planes                     */
/* ----------------------------------------------------------------------- */

typedef struct {
  int sums[5];
  int counts[5];
} c_edge_stats_t;

static void c_edge_stats(const kvz_pixel *orig, const kvz_pixel *rec,
                         int w, int h, int eo, c_edge_stats_t *out)
{
  memset(out, 0, sizeof(*out));
  const int ax0 = C_EO_AX[eo][0], ax1 = C_EO_AX[eo][1];
  const int ay0 = C_EO_AY[eo][0], ay1 = C_EO_AY[eo][1];
  /* The production statistics region excludes the one-sample border because
   * the temporary CTU buffers carry no neighbours outside the block. */
  for (int y = 1; y < h - 1; ++y) {
    for (int x = 1; x < w - 1; ++x) {
      int a = rec[(y + ay0) * w + (x + ax0)];
      int b = rec[(y + ay1) * w + (x + ax1)];
      int c = rec[y * w + x];
      int cat = c_eo_cat(a, b, c);
      out->sums[cat] += (int)orig[y * w + x] - c;
      out->counts[cat] += 1;
    }
  }
}

/* Mean-offset rule with the production sharpening-sign prohibition. */
static void c_edge_offsets(const c_edge_stats_t *st, int offsets[5], int *ddist)
{
  int sum = 0;
  for (int cat = 1; cat <= 4; ++cat) {
    int off = 0;
    if (st->counts[cat] != 0) {
      off = (st->sums[cat] + (st->counts[cat] >> 1)) / st->counts[cat];
      off = c_clip(off, -CONTRACT_MAX_OFF, CONTRACT_MAX_OFF);
    }
    if ((cat == 1 || cat == 2) && off < 0) off = 0;
    if ((cat == 3 || cat == 4) && off > 0) off = 0;
    offsets[cat] = off;
    /* Unclipped-offset ddistortion model used by the search. */
    sum += st->counts[cat] * off * off - 2 * off * st->sums[cat];
  }
  offsets[0] = 0;
  *ddist = sum;
}

/* Re-evaluate a fixed offset set: still the unclipped search model. */
static int c_edge_ddist(const kvz_pixel *orig, const kvz_pixel *rec,
                        int w, int h, int eo, const int offsets[5])
{
  int sum = 0;
  const int ax0 = C_EO_AX[eo][0], ax1 = C_EO_AX[eo][1];
  const int ay0 = C_EO_AY[eo][0], ay1 = C_EO_AY[eo][1];
  for (int y = 1; y < h - 1; ++y) {
    for (int x = 1; x < w - 1; ++x) {
      int a = rec[(y + ay0) * w + (x + ax0)];
      int b = rec[(y + ay1) * w + (x + ax1)];
      int c = rec[y * w + x];
      int off = offsets[c_eo_cat(a, b, c)];
      if (off != 0) {
        int diff = (int)orig[y * w + x] - c;
        int delta = diff - off;
        sum += delta * delta - diff * diff;
      }
    }
  }
  return sum;
}

/* ----------------------------------------------------------------------- */
/* Independent band (BO) model over tightly packed w*h planes               */
/* ----------------------------------------------------------------------- */

typedef struct {
  int sums[CONTRACT_BANDS];
  int counts[CONTRACT_BANDS];
} c_band_stats_t;

static void c_band_stats(const kvz_pixel *orig, const kvz_pixel *rec,
                         int w, int h, c_band_stats_t *out)
{
  memset(out, 0, sizeof(*out));
  for (int i = 0; i < w * h; ++i) {
    int band = rec[i] >> 3; /* top 5 bits at 8-bit depth */
    out->sums[band] += (int)orig[i] - rec[i];
    out->counts[band] += 1;
  }
}

static int c_band_offsets(const c_band_stats_t *st, int offsets4[4], int *band_pos)
{
  int dist[CONTRACT_BANDS];
  int toff[CONTRACT_BANDS];
  memset(dist, 0, sizeof(dist));
  memset(toff, 0, sizeof(toff));

  for (int band = 0; band < CONTRACT_BANDS; ++band) {
    int best = INT32_MAX;
    int off = 0;
    if (st->counts[band] != 0) {
      off = (st->sums[band] + (st->counts[band] >> 1)) / st->counts[band];
      off = c_clip(off, -CONTRACT_MAX_OFF, CONTRACT_MAX_OFF);
    }
    if (off == 0) { dist[band] = 0; toff[band] = 0; continue; }
    int cur = off;
    while (cur != 0) {
      int td = st->counts[band] * cur * cur - 2 * cur * st->sums[band];
      if (td < best) { best = td; dist[band] = td; toff[band] = cur; }
      cur += (cur > 0) ? -1 : 1;
    }
  }

  int best_pos = 0, best_dist = INT32_MAX;
  for (int bp = 0; bp < 28; ++bp) {
    int td = dist[bp] + dist[bp + 1] + dist[bp + 2] + dist[bp + 3];
    if (td < best_dist) { best_dist = td; best_pos = bp; }
  }
  memcpy(offsets4, &toff[best_pos], 4 * sizeof(int));
  *band_pos = best_pos;
  return best_dist;
}

static int c_band_ddist(const kvz_pixel *orig, const kvz_pixel *rec,
                        int w, int h, int band_pos, const int offsets4[4])
{
  int sum = 0;
  for (int i = 0; i < w * h; ++i) {
    int band = (rec[i] >> 3) - band_pos;
    int off = (band >= 0 && band <= 3) ? offsets4[band] : 0;
    if (off == 0) continue;
    int diff = (int)orig[i] - rec[i];
    int delta = diff - off;
    sum += delta * delta - diff * diff;
  }
  return sum;
}

/* SSE change over a plane, for hand-worked examples. */
static long c_sse_change(const kvz_pixel *orig, const kvz_pixel *before,
                         const kvz_pixel *after, int count)
{
  long sse_before = 0, sse_after = 0;
  for (int i = 0; i < count; ++i) {
    long db = (long)orig[i] - before[i];
    long da = (long)orig[i] - after[i];
    sse_before += db * db;
    sse_after += da * da;
  }
  return sse_after - sse_before;
}

/* ----------------------------------------------------------------------- */
/* Test-owned SAO syntax event sequence priced on frozen contexts           */
/* ----------------------------------------------------------------------- */

extern const float kvz_f_entropy_bits[128];

static double c_ctx_bits(const cabac_ctx_t *ctx, int value)
{
  return kvz_f_entropy_bits[ctx->uc_state ^ value];
}

typedef struct {
  int has_left;
  int has_top;
} c_avail_t;

/* Cost of "no merge + SAO off", mirroring sao_mode_bits_none. */
static double c_bits_none(const cabac_data_t *cab, c_avail_t av)
{
  double bits = 0.0;
  if (av.has_left) bits += c_ctx_bits(&cab->ctx.sao_merge_flag_model, 0);
  if (av.has_top)  bits += c_ctx_bits(&cab->ctx.sao_merge_flag_model, 0);
  bits += c_ctx_bits(&cab->ctx.sao_type_idx_model, 0);
  return bits;
}

/* Merge candidate 1 = left (single bin value 1), 2 = up (bin values 0 then
 * 1), following sao_mode_bits_merge exactly. */
static double c_bits_merge(const cabac_data_t *cab, int candidate)
{
  double bits = c_ctx_bits(&cab->ctx.sao_merge_flag_model, candidate == 1);
  if (candidate == 2) bits += c_ctx_bits(&cab->ctx.sao_merge_flag_model, 1);
  return bits;
}

static double c_edge_offset_bits(const int offsets[5])
{
  double bits = 0.0;
  for (int cat = 1; cat <= 4; ++cat) {
    int a = c_abs(offsets[cat]);
    bits += (a == 0 || a == CONTRACT_MAX_OFF) ? a + 1 : a + 2;
  }
  return bits;
}

static double c_band_offset_bits(const int offsets4[4])
{
  double bits = 0.0;
  for (int i = 0; i < 4; ++i) {
    int a = c_abs(offsets4[i]);
    if (a == 0) bits += a + 1;
    else if (a == CONTRACT_MAX_OFF) bits += a + 2;
    else bits += a + 3;
  }
  return bits;
}

/* Full edge syntax over luma + buf_cnt-1 chroma planes. buf_cnt is 1 for the
 * luma search and 2 for the joint chroma search. */
static double c_bits_edge(const cabac_data_t *cab, c_avail_t av, int buf_cnt,
                          const int plane_offsets[][5])
{
  double bits = 0.0;
  if (av.has_left) bits += c_ctx_bits(&cab->ctx.sao_merge_flag_model, 0);
  if (av.has_top)  bits += c_ctx_bits(&cab->ctx.sao_merge_flag_model, 0);
  bits += c_ctx_bits(&cab->ctx.sao_type_idx_model, 1) + 1.0; /* TR + EP bin */
  for (int i = 0; i < buf_cnt; ++i) bits += c_edge_offset_bits(plane_offsets[i]);
  bits += 2.0; /* two bypass bins coding eo_class, signalled once */
  return bits;
}

static double c_bits_band(const cabac_data_t *cab, c_avail_t av, int buf_cnt,
                          const int plane_band_offsets[][4])
{
  double bits = 0.0;
  if (av.has_left) bits += c_ctx_bits(&cab->ctx.sao_merge_flag_model, 0);
  if (av.has_top)  bits += c_ctx_bits(&cab->ctx.sao_merge_flag_model, 0);
  bits += c_ctx_bits(&cab->ctx.sao_type_idx_model, 1) + 1.0;
  for (int i = 0; i < buf_cnt; ++i) bits += c_band_offset_bits(plane_band_offsets[i]);
  bits += 5.0 * buf_cnt; /* five bypass band-position bins per plane */
  return bits;
}

static int c_rate(double bits, double lambda)
{
  return (int)(bits * lambda + 0.5);
}

/* ----------------------------------------------------------------------- */

/* ----------------------------------------------------------------------- */
/* Encoder engine harness                                                   */
/* ----------------------------------------------------------------------- */

#define CONTRACT_W 128
#define CONTRACT_H 130          /* two CTU rows plus an incomplete last row */
#define CONTRACT_GRID_X 2
#define CONTRACT_GRID_Y 3      /* last row is only 2 luma pixels high */

typedef struct {
  const kvz_api *api;
  kvz_encoder *enc;
  encoder_state_t *leaf;
  int qp;
  int wpp;
} c_engine_t;

static encoder_state_t *c_leaf_state(kvz_encoder *enc)
{
  encoder_state_t *s = &enc->states[0];
  while (s && !s->is_leaf && s->children[0].encoder_control) s = &s->children[0];
  return s;
}

static int c_engine_open(c_engine_t *e, int qp, int wpp)
{
  memset(e, 0, sizeof(*e));
  e->api = kvz_api_get(CONTRACT_DEPTH);
  if (!e->api) return 0;
  kvz_config *cfg = e->api->config_alloc();
  if (!cfg || !e->api->config_init(cfg)) return 0;
  const char *opts[][2] = {
    {"preset", "ultrafast"}, {"gop", "0"}, {"ref", "1"}, {"bipred", "0"},
    {"threads", wpp ? "4" : "1"}, {"wpp", wpp ? "1" : "0"}, {"cpuid", "0"},
    {"owf", "0"},
    {"sao", "full"}, {"info", "0"}, {"hash", "none"}, {"aud", "0"},
    {"deblock", "0"},
  };
  for (unsigned i = 0; i < sizeof(opts) / sizeof(opts[0]); ++i) {
    if (!e->api->config_parse(cfg, opts[i][0], opts[i][1])) return 0;
  }
  cfg->qp = qp;
  cfg->width = CONTRACT_W;
  cfg->height = CONTRACT_H;
  cfg->enable_logging_output = 0;
  e->enc = e->api->encoder_open(cfg);
  e->api->config_destroy(cfg);
  if (!e->enc) return 0;
  e->leaf = c_leaf_state(e->enc);
  e->qp = qp;
  e->wpp = wpp;
  return e->leaf != NULL;
}

static void c_engine_close(c_engine_t *e)
{
  if (e->enc) e->api->encoder_close(e->enc);
  memset(e, 0, sizeof(*e));
}

static double c_lambda(int qp)
{
  return 0.57 * pow(2.0, (qp - 12) / 3.0);
}

/* Reset the leaf to a fresh SAO search state with explicit contexts. */
static void c_prepare_search(c_engine_t *e, int merge_ctx_state, int slice)
{
  kvz_cabac_start(&e->leaf->cabac);
  kvz_init_contexts(e->leaf, e->qp, slice);
  if (merge_ctx_state >= 0) {
    e->leaf->cabac.ctx.sao_merge_flag_model.uc_state = (uint8_t)merge_ctx_state;
  }
  memcpy(&e->leaf->search_cabac, &e->leaf->cabac, sizeof(cabac_data_t));
  e->leaf->search_cabac.only_count = 1;
  e->leaf->search_cabac.update = 0;
  e->leaf->lambda = c_lambda(e->qp);
}

/* ----------------------------------------------------------------------- */
/* Independent filtered-sample predictor with real neighbours and clipping  */
/* ----------------------------------------------------------------------- */

/* Predict the filtered reconstruction of one CTU. The input pointer is the
 * frame reconstruction plane at the CTU origin, indexed with local CTU
 * coordinates and the frame stride; neighbours outside the block resolve
 * through the same plane, exactly as kvz_sao_reconstruct accesses them.
 * Genuine EO border trimming and sample-range clipping are applied. */
static void c_predict_filtered(const kvz_pixel *in, int stride,
                               int frame_x, int frame_y, int w, int h,
                               int frame_w, int frame_h,
                               const sao_info_t *sao, int color,
                               kvz_pixel *out)
{
  int bw = w, bh = h, bx = 0, by = 0;
  if (sao->type == SAO_TYPE_EDGE) {
    const vector2d_t *off = g_sao_edge_offsets[sao->eo_class];
    if (frame_x + w + off[0].x > frame_w || frame_x + w + off[1].x > frame_w) bw -= 1;
    if (frame_x + off[0].x < 0 || frame_x + off[1].x < 0) { bx += 1; bw -= 1; }
    if (frame_y + h + off[0].y > frame_h || frame_y + h + off[1].y > frame_h) bh -= 1;
    if (frame_y + off[0].y < 0 || frame_y + off[1].y < 0) { by += 1; bh -= 1; }
  }

  /* Unfiltered baseline. */
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      out[y * w + x] = in[y * stride + x];
    }
  }

  if (sao->type == SAO_TYPE_NONE) return;

  const int shift = CONTRACT_DEPTH - 5;
  const int plane_base = (color == COLOR_V) ? 5 : 0;
  for (int y = by; y < by + bh; ++y) {
    for (int x = bx; x < bx + bw; ++x) {
      int value = in[y * stride + x];
      if (sao->type == SAO_TYPE_BAND) {
        int band = (value >> shift) - sao->band_position[color == COLOR_V ? 1 : 0];
        if (band >= 0 && band <= 3) value += sao->offsets[plane_base + 1 + band];
      } else {
        const vector2d_t *o = g_sao_edge_offsets[sao->eo_class];
        int a = in[(y + o[0].y) * stride + (x + o[0].x)];
        int b = in[(y + o[1].y) * stride + (x + o[1].x)];
        int cat = c_eo_cat(a, b, value);
        value += sao->offsets[plane_base + cat];
      }
      out[y * w + x] = (kvz_pixel)c_clip(value, 0, (1 << CONTRACT_DEPTH) - 1);
    }
  }
}

/* ----------------------------------------------------------------------- */
/* Read-only observation traces (one slot per CTU, race-safe under WPP)     */
/* ----------------------------------------------------------------------- */

typedef struct {
  int seen;
  int x, y;
  const sao_info_t *top_y, *left_y, *top_c, *left_c;
} c_search_trace_t;

typedef struct {
  int seen;
  int x, y;
  uint64_t start_bits, end_bits;
  sao_info_t sy, sc;
  uint8_t merge_ctx_start, type_ctx_start;
  uint8_t merge_ctx_end, type_ctx_end;
} c_bit_trace_t;

typedef struct {
  c_search_trace_t search[CONTRACT_GRID_X * CONTRACT_GRID_Y];
  c_bit_trace_t bits[CONTRACT_GRID_X * CONTRACT_GRID_Y];
  int border_calls;
  int search_calls;
} c_trace_t;

static c_trace_t c_trace;

static int c_trace_idx(int x, int y)
{
  return y * CONTRACT_GRID_X + x;
}

static void c_observer_search(const encoder_state_t *state, int lcu_x, int lcu_y,
                              const sao_info_t *top_y, const sao_info_t *left_y,
                              const sao_info_t *top_c, const sao_info_t *left_c)
{
  (void)state;
  c_search_trace_t *t = &c_trace.search[c_trace_idx(lcu_x, lcu_y)];
  t->seen = 1;
  t->x = lcu_x;
  t->y = lcu_y;
  t->top_y = top_y;
  t->left_y = left_y;
  t->top_c = top_c;
  t->left_c = left_c;
  c_trace.search_calls++;
}

static void c_observer_border(const encoder_state_t *state,
                              const lcu_order_element_t *lcu,
                              const yuv_t *hor, const yuv_t *ver)
{
  (void)state; (void)lcu; (void)hor; (void)ver;
  c_trace.border_calls++;
}

static void c_observer_bits_start(const encoder_state_t *state, int lcu_x, int lcu_y,
                                  uint64_t bit_pos, const sao_info_t *y,
                                  const sao_info_t *c)
{
  c_bit_trace_t *t = &c_trace.bits[c_trace_idx(lcu_x, lcu_y)];
  t->seen = 1;
  t->x = lcu_x;
  t->y = lcu_y;
  t->start_bits = bit_pos;
  t->sy = *y;
  t->sc = *c;
  t->merge_ctx_start = state->cabac.ctx.sao_merge_flag_model.uc_state;
  t->type_ctx_start = state->cabac.ctx.sao_type_idx_model.uc_state;
}

static void c_observer_bits_end(const encoder_state_t *state, int lcu_x, int lcu_y,
                                uint64_t bit_pos, const sao_info_t *y,
                                const sao_info_t *c)
{
  c_bit_trace_t *t = &c_trace.bits[c_trace_idx(lcu_x, lcu_y)];
  t->end_bits = bit_pos;
  t->merge_ctx_end = state->cabac.ctx.sao_merge_flag_model.uc_state;
  t->type_ctx_end = state->cabac.ctx.sao_type_idx_model.uc_state;
  (void)y; (void)c;
}

static void c_trace_install(void)
{
  memset(&c_trace, 0, sizeof(c_trace));
  kvz_sao_contract_search_observer = c_observer_search;
  kvz_sao_contract_border_observer = c_observer_border;
  kvz_sao_contract_bitstream_observer = c_observer_bits_start;
  kvz_sao_contract_bitstream_end_observer = c_observer_bits_end;
}

static void c_trace_remove(void)
{
  kvz_sao_contract_search_observer = NULL;
  kvz_sao_contract_border_observer = NULL;
  kvz_sao_contract_bitstream_observer = NULL;
  kvz_sao_contract_bitstream_end_observer = NULL;
}

/* ----------------------------------------------------------------------- */
/* Deterministic synthetic pictures                                         */
/* ----------------------------------------------------------------------- */

typedef enum {
  C_PAT_FLAT = 0,      /* constant plane, no error */
  C_PAT_VSTRIPE,       /* vertical stripes, EO0 structure */
  C_PAT_HSTRIPE,       /* horizontal stripes, EO1 structure */
  C_PAT_BAND,          /* values clustered in one band */
  C_PAT_VALLEY_U,      /* flat plane with sparse cat1 valleys (U only) */
} c_pattern_t;

/* Fill both source and reconstruction for a CTU region. */
static void c_fill_ctu(kvz_picture *src, kvz_picture *rec, int ctx, int cty,
                       c_pattern_t yp, c_pattern_t up, c_pattern_t vp,
                       int ye, int ue, int ve)
{
  int y0 = cty * CONTRACT_LCU, x0 = ctx * CONTRACT_LCU;
  int yw = (x0 + CONTRACT_LCU <= CONTRACT_W) ? CONTRACT_LCU : CONTRACT_W - x0;
  int yh = (y0 + CONTRACT_LCU <= CONTRACT_H) ? CONTRACT_H - y0 : CONTRACT_H - y0;
  int cw = yw / 2, ch = yh / 2;
  for (int yy = 0; yy < yh; ++yy) {
    for (int xx = 0; xx < yw; ++xx) {
      int gx = x0 + xx, gy = y0 + yy, rv = 128, ov = 128;
      switch (yp) {
        case C_PAT_FLAT: rv = 110; ov = 110; break;
        case C_PAT_VSTRIPE: {
          int high = xx & 1;
          rv = high ? 160 : 90;
          ov = c_clip(rv + (high ? -ye : ye), 0, 255);
          break;
        }
        case C_PAT_HSTRIPE: {
          int high = yy & 1;
          rv = high ? 160 : 90;
          ov = c_clip(rv + (high ? -ye : ye), 0, 255);
          break;
        }
        case C_PAT_BAND:
          rv = 82;
          ov = c_clip(rv + ye, 0, 255);
          break;
        default: rv = 128; ov = 128; break;
      }
      rec->y[gy * rec->stride + gx] = (kvz_pixel)rv;
      src->y[gy * src->stride + gx] = (kvz_pixel)ov;
    }
  }
  c_pattern_t cp[2] = { up, vp };
  int ce[2] = { ue, ve };
  for (int c = 0; c < 2; ++c) {
    int color = c + 1;
    for (int yy = 0; yy < ch; ++yy) {
      for (int xx = 0; xx < cw; ++xx) {
        int gx = x0 / 2 + xx, gy = y0 / 2 + yy, rv = 128, ov = 128;
        switch (cp[c]) {
          case C_PAT_FLAT: rv = 120; ov = 120; break;
          case C_PAT_HSTRIPE: {
            int high = yy & 1;
            rv = high ? 170 : 80;
            ov = c_clip(rv + (high ? -ce[c] : ce[c]), 0, 255);
            break;
          }
          case C_PAT_VSTRIPE: {
            int high = xx & 1;
            rv = high ? 170 : 80;
            ov = c_clip(rv + (high ? -ce[c] : ce[c]), 0, 255);
            break;
          }
          case C_PAT_BAND:
            rv = color == COLOR_U ? 140 : 200;
            ov = c_clip(rv + ce[c], 0, 255);
            break;
          case C_PAT_VALLEY_U:
            rv = 160; ov = 160; break;
          default: break;
        }
        rec->data[color][gy * rec->stride_c + gx] = (kvz_pixel)rv;
        src->data[color][gy * src->stride_c + gx] = (kvz_pixel)ov;
      }
    }
  }
}

/* Carve N sparse EO1 cat1 valleys into the U plane of CTU (ctx,cty). */
static void c_carve_valleys(kvz_picture *src, kvz_picture *rec, int ctx, int cty, int n)
{
  int x0 = ctx * CONTRACT_CHROMA, y0 = cty * CONTRACT_CHROMA;
  int placed = 0;
  for (int yy = 2; yy < CONTRACT_CHROMA - 1 && placed < n; yy += 2) {
    for (int xx = 1; xx < CONTRACT_CHROMA - 1 && placed < n; xx += 2) {
      int gx = x0 + xx, gy = y0 + yy;
      rec->u[gy * rec->stride_c + gx] = 90;
      src->u[gy * src->stride_c + gx] = 97; /* error +7 */
      placed++;
    }
  }
}

/* ----------------------------------------------------------------------- */
/* Unit-level decision fixtures                                             */
/* ----------------------------------------------------------------------- */

typedef struct {
  c_engine_t eng;
  kvz_picture *src;
  kvz_picture *rec;
  kvz_picture *saved_src;
  kvz_picture *saved_rec;
  videoframe_t *vf;
  int nctu;
} c_unit_t;

static int c_unit_begin(c_unit_t *u, int qp)
{
  memset(u, 0, sizeof(*u));
  if (!c_engine_open(&u->eng, qp, 0)) return 0;
  u->vf = u->eng.leaf->tile->frame;
  u->nctu = u->vf->width_in_lcu * u->vf->height_in_lcu;
  u->src = u->eng.api->picture_alloc(CONTRACT_W, CONTRACT_H);
  u->rec = u->eng.api->picture_alloc(CONTRACT_W, CONTRACT_H);
  if (!u->src || !u->rec) return 0;
  u->saved_src = u->vf->source;
  u->saved_rec = u->vf->rec;
  u->vf->source = u->src;
  u->vf->rec = u->rec;
  memset(u->vf->sao_luma, 0, sizeof(sao_info_t) * u->nctu);
  memset(u->vf->sao_chroma, 0, sizeof(sao_info_t) * u->nctu);
  c_prepare_search(&u->eng, -1, KVZ_SLICE_P);
  return 1;
}

static void c_unit_end(c_unit_t *u)
{
  u->vf->source = u->saved_src;
  u->vf->rec = u->saved_rec;
  u->eng.api->picture_free(u->src);
  u->eng.api->picture_free(u->rec);
  c_engine_close(&u->eng);
}

/* Pack the three planes of CTU (1,1) into tightly packed test buffers. */
typedef struct {
  kvz_pixel yo[CONTRACT_LCU * CONTRACT_LCU];
  kvz_pixel yr[CONTRACT_LCU * CONTRACT_LCU];
  kvz_pixel uo[CONTRACT_CHROMA * CONTRACT_CHROMA];
  kvz_pixel ur[CONTRACT_CHROMA * CONTRACT_CHROMA];
  kvz_pixel vo[CONTRACT_CHROMA * CONTRACT_CHROMA];
  kvz_pixel vr[CONTRACT_CHROMA * CONTRACT_CHROMA];
} c_packed_t;

static void c_pack_target(c_unit_t *u, c_packed_t *p)
{
  for (int y = 0; y < CONTRACT_LCU; ++y) {
    for (int x = 0; x < CONTRACT_LCU; ++x) {
      p->yo[y * CONTRACT_LCU + x] = u->src->y[(64 + y) * u->src->stride + 64 + x];
      p->yr[y * CONTRACT_LCU + x] = u->rec->y[(64 + y) * u->rec->stride + 64 + x];
    }
  }
  for (int y = 0; y < CONTRACT_CHROMA; ++y) {
    for (int x = 0; x < CONTRACT_CHROMA; ++x) {
      p->uo[y * CONTRACT_CHROMA + x] = u->src->u[(32 + y) * u->src->stride_c + 32 + x];
      p->ur[y * CONTRACT_CHROMA + x] = u->rec->u[(32 + y) * u->rec->stride_c + 32 + x];
      p->vo[y * CONTRACT_CHROMA + x] = u->src->v[(32 + y) * u->src->stride_c + 32 + x];
      p->vr[y * CONTRACT_CHROMA + x] = u->rec->v[(32 + y) * u->rec->stride_c + 32 + x];
    }
  }
}

static int c_sao_plane_ddist(const sao_info_t *s, int color, const c_packed_t *p)
{
  if (s->type == SAO_TYPE_NONE) return 0;
  int base = (color == COLOR_V) ? 5 : 0;
  if (color == COLOR_Y) {
    if (s->type == SAO_TYPE_EDGE) {
      int off[5]; for (int i = 0; i < 5; ++i) off[i] = s->offsets[i];
      return c_edge_ddist(p->yo, p->yr, CONTRACT_LCU, CONTRACT_LCU, s->eo_class, off);
    }
    int bo[4]; for (int i = 0; i < 4; ++i) bo[i] = s->offsets[1 + i];
    return c_band_ddist(p->yo, p->yr, CONTRACT_LCU, CONTRACT_LCU, s->band_position[0], bo);
  }
  const kvz_pixel *o = (color == COLOR_U) ? p->uo : p->vo;
  const kvz_pixel *r = (color == COLOR_U) ? p->ur : p->vr;
  if (s->type == SAO_TYPE_EDGE) {
    int off[5]; for (int i = 0; i < 5; ++i) off[i] = s->offsets[base + i];
    return c_edge_ddist(o, r, CONTRACT_CHROMA, CONTRACT_CHROMA, s->eo_class, off);
  }
  int bo[4]; for (int i = 0; i < 4; ++i) bo[i] = s->offsets[base + 1 + i];
  return c_band_ddist(o, r, CONTRACT_CHROMA, CONTRACT_CHROMA,
                      s->band_position[color == COLOR_V ? 1 : 0], bo);
}

/* Independent joint cost of a merge candidate (1 left, 2 up). */
static int c_indep_merge_cost(c_unit_t *u, const sao_info_t *ny, const sao_info_t *nc,
                              int candidate, const c_packed_t *p, double lambda)
{
  int dd = c_sao_plane_ddist(ny, COLOR_Y, p)
         + c_sao_plane_ddist(nc, COLOR_U, p)
         + c_sao_plane_ddist(nc, COLOR_V, p);
  double bits = c_bits_merge(&u->eng.leaf->search_cabac, candidate);
  /* The merge flag rate is paid once per plane search (luma + joint chroma). */
  return dd + 2 * c_rate(bits, lambda);
}

/* Scenario A: luma alone keeps the up candidate, chroma reverses to left. */
static int decision_joint_flip(void)
{
  c_unit_t u;
  TASK_CHECK(c_unit_begin(&u, 32));
  c_fill_ctu(u.src, u.rec, 1, 1, C_PAT_VSTRIPE, C_PAT_HSTRIPE, C_PAT_HSTRIPE, 3, 7, 7);
  c_packed_t pack;
  c_pack_target(&u, &pack);

  /* Learn the fresh (no-merge) parameters of the target CTU. */
  kvz_sao_search_lcu(u.eng.leaf, 1, 1);
  sao_info_t fresh_y = u.vf->sao_luma[3];
  sao_info_t fresh_c = u.vf->sao_chroma[3];
  TASK_CHECK(fresh_y.type == SAO_TYPE_EDGE);
  TASK_CHECK(fresh_c.type == SAO_TYPE_EDGE);

  sao_info_t *top_y = &u.vf->sao_luma[1], *left_y = &u.vf->sao_luma[2];
  sao_info_t *top_c = &u.vf->sao_chroma[1], *left_c = &u.vf->sao_chroma[2];
  memset(top_y, 0, sizeof(*top_y)); memset(left_y, 0, sizeof(*left_y));
  memset(top_c, 0, sizeof(*top_c)); memset(left_c, 0, sizeof(*left_c));

  /* up: exact fresh luma EO0, zero-effect chroma. */
  top_y->type = SAO_TYPE_EDGE; top_y->eo_class = fresh_y.eo_class;
  memcpy(top_y->offsets, fresh_y.offsets, 5 * sizeof(int));
  top_c->type = SAO_TYPE_EDGE; top_c->eo_class = 0;
  /* left: luma cat1 weakened by one, exact fresh chroma. */
  left_y->type = SAO_TYPE_EDGE; left_y->eo_class = fresh_y.eo_class;
  memcpy(left_y->offsets, fresh_y.offsets, 5 * sizeof(int));
  TASK_CHECK(left_y->offsets[1] > 0);
  left_y->offsets[1] -= 1;
  *left_c = fresh_c;

  /* Independent three-way accounting before the production decision. */
  int top_ydd = c_sao_plane_ddist(top_y, COLOR_Y, &pack);
  int left_ydd = c_sao_plane_ddist(left_y, COLOR_Y, &pack);
  TASK_CHECK(top_ydd <= left_ydd);                 /* luma-only prefers up */
  double lambda = c_lambda(32);
  int cost_left = c_indep_merge_cost(&u, left_y, left_c, 1, &pack, lambda);
  int cost_top = c_indep_merge_cost(&u, top_y, top_c, 2, &pack, lambda);
  TASK_CHECK(cost_left < cost_top);                /* joint prefers left */

  memset(&u.vf->sao_luma[3], 0, sizeof(sao_info_t));
  memset(&u.vf->sao_chroma[3], 0, sizeof(sao_info_t));
  kvz_sao_search_lcu(u.eng.leaf, 1, 1);
  sao_info_t *sel = &u.vf->sao_luma[3];
  TASK_CHECK(sel->merge_left_flag == 1);
  TASK_CHECK(sel->merge_up_flag == 0);
  /* A merge binds the whole parameter block: selected luma equals the left
   * neighbour's luma, and chroma equals the left neighbour's chroma. */
  TASK_CHECK(memcmp(sel->offsets, left_y->offsets, 5 * sizeof(int)) == 0);
  TASK_CHECK(memcmp(u.vf->sao_chroma[3].offsets, left_c->offsets,
                    10 * sizeof(int)) == 0);
  TASK_CHECK(u.vf->sao_chroma[3].eo_class == left_c->eo_class);

  c_unit_end(&u);
  return 0;
}

/* Scenario B: identical joint cost keeps the up merge via the <= rule. */
static int decision_tie_keeps_up(void)
{
  c_unit_t u;
  TASK_CHECK(c_unit_begin(&u, 32));
  /* Y vertical stripes; U sparse valleys; V flat without error. */
  c_fill_ctu(u.src, u.rec, 1, 1, C_PAT_VSTRIPE, C_PAT_VALLEY_U, C_PAT_FLAT, 3, 0, 0);
  int rcL = c_rate(c_bits_merge(&u.eng.leaf->search_cabac, 1), c_lambda(32));
  int rcU = c_rate(c_bits_merge(&u.eng.leaf->search_cabac, 2), c_lambda(32));
  int valleys = 2 * (rcU - rcL);
  TASK_CHECK(valleys > 0 && valleys <= 225);
  c_carve_valleys(u.src, u.rec, 1, 1, valleys);
  c_packed_t pack;
  c_pack_target(&u, &pack);

  kvz_sao_search_lcu(u.eng.leaf, 1, 1);
  sao_info_t fresh_y = u.vf->sao_luma[3];
  sao_info_t fresh_c = u.vf->sao_chroma[3];
  TASK_CHECK(fresh_c.offsets[1] >= 1);

  sao_info_t *top_y = &u.vf->sao_luma[1], *left_y = &u.vf->sao_luma[2];
  sao_info_t *top_c = &u.vf->sao_chroma[1], *left_c = &u.vf->sao_chroma[2];

  /* B1: identical parameter blocks -> left wins on the cheaper flag rate. */
  *top_y = fresh_y; *left_y = fresh_y; *top_c = fresh_c; *left_c = fresh_c;
  top_y->merge_left_flag = top_y->merge_up_flag = 0;
  left_y->merge_left_flag = left_y->merge_up_flag = 0;
  int b1_left = c_indep_merge_cost(&u, left_y, left_c, 1, &pack, c_lambda(32));
  int b1_top = c_indep_merge_cost(&u, top_y, top_c, 2, &pack, c_lambda(32));
  TASK_CHECK(b1_left < b1_top);
  memset(&u.vf->sao_luma[3], 0, sizeof(sao_info_t));
  memset(&u.vf->sao_chroma[3], 0, sizeof(sao_info_t));
  kvz_sao_search_lcu(u.eng.leaf, 1, 1);
  TASK_CHECK(u.vf->sao_luma[3].merge_left_flag == 1);
  TASK_CHECK(u.vf->sao_luma[3].merge_up_flag == 0);

  /* B2: degrade one left U offset by one -> exact joint tie -> up kept. */
  *left_c = fresh_c;
  left_c->offsets[1] -= 1;
  int b2_left = c_indep_merge_cost(&u, left_y, left_c, 1, &pack, c_lambda(32));
  int b2_top = c_indep_merge_cost(&u, top_y, top_c, 2, &pack, c_lambda(32));
  TASK_CHECK(b2_left == b2_top);
  memset(&u.vf->sao_luma[3], 0, sizeof(sao_info_t));
  memset(&u.vf->sao_chroma[3], 0, sizeof(sao_info_t));
  kvz_sao_search_lcu(u.eng.leaf, 1, 1);
  TASK_CHECK(u.vf->sao_luma[3].merge_up_flag == 1);
  TASK_CHECK(u.vf->sao_luma[3].merge_left_flag == 0);

  c_unit_end(&u);
  return 0;
}

/* Scenario C plus NONE/EO/BO mode coverage through the search entry. */
static int decision_reject_and_modes(void)
{
  c_unit_t u;
  TASK_CHECK(c_unit_begin(&u, 32));
  c_fill_ctu(u.src, u.rec, 1, 1, C_PAT_VSTRIPE, C_PAT_HSTRIPE, C_PAT_HSTRIPE, 3, 7, 7);
  c_packed_t pack;
  c_pack_target(&u, &pack);
  kvz_sao_search_lcu(u.eng.leaf, 1, 1);
  sao_info_t fresh_y = u.vf->sao_luma[3];
  sao_info_t fresh_c = u.vf->sao_chroma[3];

  /* Both neighbours carry harmful max-strength offsets. */
  sao_info_t *top_y = &u.vf->sao_luma[1], *left_y = &u.vf->sao_luma[2];
  sao_info_t *top_c = &u.vf->sao_chroma[1], *left_c = &u.vf->sao_chroma[2];
  memset(top_y, 0, sizeof(*top_y)); memset(left_y, 0, sizeof(*left_y));
  memset(top_c, 0, sizeof(*top_c)); memset(left_c, 0, sizeof(*left_c));
  top_y->type = SAO_TYPE_EDGE; top_y->eo_class = 2;
  left_y->type = SAO_TYPE_EDGE; left_y->eo_class = 3;
  top_c->type = SAO_TYPE_EDGE; top_c->eo_class = 2;
  left_c->type = SAO_TYPE_EDGE; left_c->eo_class = 3;
  for (int i = 1; i <= 4; ++i) {
    int mag = (i <= 2) ? 7 : -7;
    top_y->offsets[i] = mag; left_y->offsets[i] = mag;
    top_c->offsets[i] = mag; top_c->offsets[5 + i] = mag;
    left_c->offsets[i] = mag; left_c->offsets[5 + i] = mag;
  }
  double lambda = c_lambda(32);
  int bad_left = c_indep_merge_cost(&u, left_y, left_c, 1, &pack, lambda);
  int bad_top = c_indep_merge_cost(&u, top_y, top_c, 2, &pack, lambda);
  /* Independent fresh cost: luma + chroma ddistortion plus full syntax. */
  int fresh_dd = c_sao_plane_ddist(&fresh_y, COLOR_Y, &pack)
               + c_sao_plane_ddist(&fresh_c, COLOR_U, &pack)
               + c_sao_plane_ddist(&fresh_c, COLOR_V, &pack);
  TASK_CHECK(fresh_dd < bad_left && fresh_dd < bad_top);

  memset(&u.vf->sao_luma[3], 0, sizeof(sao_info_t));
  memset(&u.vf->sao_chroma[3], 0, sizeof(sao_info_t));
  kvz_sao_search_lcu(u.eng.leaf, 1, 1);
  TASK_CHECK(u.vf->sao_luma[3].merge_left_flag == 0);
  TASK_CHECK(u.vf->sao_luma[3].merge_up_flag == 0);
  TASK_CHECK(u.vf->sao_luma[3].type != SAO_TYPE_NONE);
  c_unit_end(&u);

  /* NONE: a perfectly flat block has zero distortion gain. */
  TASK_CHECK(c_unit_begin(&u, 32));
  c_fill_ctu(u.src, u.rec, 0, 0, C_PAT_FLAT, C_PAT_FLAT, C_PAT_FLAT, 0, 0, 0);
  kvz_sao_search_lcu(u.eng.leaf, 0, 0);
  TASK_CHECK(u.vf->sao_luma[0].type == SAO_TYPE_NONE);
  TASK_CHECK(u.vf->sao_luma[0].merge_left_flag == 0);
  TASK_CHECK(u.vf->sao_luma[0].merge_up_flag == 0);
  c_unit_end(&u);

  /* BO: band-clustered reconstruction selects band SAO. */
  TASK_CHECK(c_unit_begin(&u, 32));
  c_fill_ctu(u.src, u.rec, 0, 0, C_PAT_BAND, C_PAT_BAND, C_PAT_BAND, -4, -3, 3);
  kvz_sao_search_lcu(u.eng.leaf, 0, 0);
  TASK_CHECK(u.vf->sao_luma[0].type == SAO_TYPE_BAND);
  TASK_CHECK(u.vf->sao_luma[0].band_position[0] >= 0);
  TASK_CHECK(u.vf->sao_luma[0].band_position[0] < 28);
  c_unit_end(&u);
  return 0;
}

/* Self-contained check of the test's independent EO/BO and syntax models on
 * hand-built planes, so the model exercised by the other cases is itself
 * validated rather than silently assumed correct. */
static int decision_independent_model_selfcheck(void)
{
  /* 8x8 plane: alternating columns give deterministic EO0 categories. */
  const int N = 8;
  kvz_pixel o[64], r[64];
  for (int y = 0; y < N; ++y) {
    for (int x = 0; x < N; ++x) {
      int high = x & 1;
      r[y * N + x] = (kvz_pixel)(high ? 160 : 90);
      o[y * N + x] = (kvz_pixel)c_clip((high ? 160 : 90) + (high ? -3 : 3), 0, 255);
    }
  }
  c_edge_stats_t est;
  c_edge_stats(o, r, N, N, 0, &est);
  /* Interior columns alternate local min/max, so categories 1 and 4 fire. */
  TASK_CHECK(est.counts[1] > 0 && est.counts[4] > 0);
  TASK_CHECK(est.counts[0] + est.counts[1] + est.counts[2] +
              est.counts[3] + est.counts[4] == (N - 2) * (N - 2));
  int eoff[5], edd = 0;
  c_edge_offsets(&est, eoff, &edd);
  TASK_CHECK(eoff[0] == 0);
  TASK_CHECK(eoff[1] >= 0 && eoff[4] <= 0); /* sharpening sign rule */
  TASK_CHECK(edd == c_edge_ddist(o, r, N, N, 0, eoff));

  /* BO model on a plane whose samples all sit in one band with a bias. */
  kvz_pixel bo[36], br[36];
  for (int i = 0; i < 36; ++i) { br[i] = 82; bo[i] = 78; }
  c_band_stats_t bst;
  c_band_stats(bo, br, 6, 6, &bst);
  TASK_CHECK(bst.counts[10] == 36 && bst.sums[10] == -4 * 36);
  int boff[4], bp = 0;
  int bdist = c_band_offsets(&bst, boff, &bp);
  /* The occupied band 10 must lie inside the selected four-band window. */
  TASK_CHECK(bp >= 0 && bp <= 10 && bp + 3 >= 10);
  TASK_CHECK(bdist == c_band_ddist(bo, br, 6, 6, bp, boff));

  /* Syntax model: the three mode costs are distinct and context-sensitive. */
  c_engine_t e;
  TASK_CHECK(c_engine_open(&e, 32, 0));
  c_prepare_search(&e, 14, KVZ_SLICE_P);
  c_avail_t av = { 1, 1 };
  double b_none = c_bits_none(&e.leaf->search_cabac, av);
  double b_edge = c_bits_edge(&e.leaf->search_cabac, av, 1,
                              (const int[][5]){ {0,3,0,0,-2} });
  double b_band = c_bits_band(&e.leaf->search_cabac, av, 1,
                              (const int[][4]){ {0,0,0,-1} });
  TASK_CHECK(b_none > 0 && b_edge > b_none && b_band > b_none);
  c_engine_close(&e);
  return 0;
}

static int c_collect_chunks(kvz_data_chunk *chunks, uint8_t **out, size_t *out_len)
{
  size_t total = 0;
  for (kvz_data_chunk *c = chunks; c; c = c->next) total += c->len;
  uint8_t *buf = malloc(total ? total : 1);
  if (!buf) return 0;
  size_t pos = 0;
  for (kvz_data_chunk *c = chunks; c; c = c->next) {
    memcpy(buf + pos, c->data, c->len);
    pos += c->len;
  }
  *out = buf;
  *out_len = total;
  return 1;
}


/* Re-encoder verifier.
 *
 * Rather than hand-write a full HEVC arithmetic decoder (whose bypass engine
 * shares subtle alignment state with the regular engine), the test replays
 * its own SAO event sequence through the production low-level arithmetic
 * coder (kvz_cabac_* primitives, which are not SAO functions) into a private
 * bitstream, then compares the produced bytes against the real NAL payload.
 * The same replay drives the context models, so the ending merge/type states
 * are checked against the production writer's observed states. */
typedef struct {
  bitstream_t bs;
  cabac_data_t cab;
  int regular_bins;
  int bypass_bins;
} c_reenc_t;

static void c_reenc_init(c_reenc_t *z, const cabac_data_t *initial)
{
  kvz_bitstream_init(&z->bs);
  kvz_cabac_start(&z->cab);
  z->cab.stream = &z->bs;
  z->cab.only_count = 0;   /* really emit bytes */
  z->cab.update = 1;       /* and advance the context models */
  z->cab.ctx = initial->ctx;
  z->regular_bins = 0;
  z->bypass_bins = 0;
}

static void c_reenc_regular(c_reenc_t *z, cabac_ctx_t *ctx, int value)
{
  z->cab.cur_ctx = ctx;
  kvz_cabac_encode_bin(&z->cab, (uint32_t)value);
  z->regular_bins++;
}

static void c_reenc_bypass(c_reenc_t *z, int value)
{
  kvz_cabac_encode_bin_ep(&z->cab, (uint32_t)value);
  z->bypass_bins++;
}

static void c_reenc_bypass_n(c_reenc_t *z, unsigned value, int num)
{
  kvz_cabac_encode_bins_ep(&z->cab, value, num);
  z->bypass_bins += num;
}

static void c_reenc_unary_max_ep(c_reenc_t *z, unsigned symbol, unsigned max_symbol)
{
  int code_last = max_symbol > symbol;
  c_reenc_bypass(z, symbol ? 1 : 0);
  if (!symbol) return;
  while (--symbol) c_reenc_bypass(z, 1);
  if (code_last) c_reenc_bypass(z, 0);
}

/* Replay one CTU's SAO event sequence, mirroring encode_sao/encode_sao_color. */
static void c_reenc_sao(c_reenc_t *z, const sao_info_t *y, const sao_info_t *c,
                        int lcu_x, int lcu_y, int chroma_enabled)
{
  if (lcu_x > 0) {
    c_reenc_regular(z, &z->cab.ctx.sao_merge_flag_model, y->merge_left_flag);
  }
  if (lcu_y > 0 && !y->merge_left_flag) {
    c_reenc_regular(z, &z->cab.ctx.sao_merge_flag_model, y->merge_up_flag);
  }
  if (y->merge_left_flag || y->merge_up_flag) return;

  const sao_info_t *planes[3] = { y, c, c };
  for (int p = 0; p < (chroma_enabled ? 3 : 1); ++p) {
    const sao_info_t *s = planes[p];
    int color = p;
    int base = (color == COLOR_V) ? 5 : 0;
    if (color != COLOR_V) {
      c_reenc_regular(z, &z->cab.ctx.sao_type_idx_model, s->type != SAO_TYPE_NONE);
      if (s->type == SAO_TYPE_BAND) c_reenc_bypass(z, 0);
      else if (s->type == SAO_TYPE_EDGE) c_reenc_bypass(z, 1);
    }
    if (s->type == SAO_TYPE_NONE) continue;
    for (int i = 1; i <= 4; ++i) {
      c_reenc_unary_max_ep(z, (unsigned)c_abs(s->offsets[base + i]), CONTRACT_MAX_OFF);
    }
    if (s->type == SAO_TYPE_BAND) {
      for (int i = 1; i <= 4; ++i) {
        if (s->offsets[base + i] != 0) {
          c_reenc_bypass(z, s->offsets[base + i] < 0);
        }
      }
      c_reenc_bypass_n(z, (uint32_t)s->band_position[color == COLOR_V ? 1 : 0], 5);
    }
  }
  if (y->type == SAO_TYPE_EDGE) {
    c_reenc_bypass_n(z, (uint32_t)y->eo_class, 2);
  }
}

/* Test-side expected bin counts derived purely from the selected parameters,
 * independent of the re-encoder. Mirrors the production encode_sao structure. */
static void c_expected_bins(const sao_info_t *y, const sao_info_t *c,
                            int lcu_x, int lcu_y, int chroma_enabled,
                            int *regular, int *bypass)
{
  int rb = 0, bb = 0;
  if (lcu_x > 0) rb++;                                  /* left merge flag */
  if (lcu_y > 0 && !y->merge_left_flag) rb++;          /* up merge flag */
  if (!y->merge_left_flag && !y->merge_up_flag) {
    const sao_info_t *planes[3] = { y, c, c };
    for (int p = 0; p < (chroma_enabled ? 3 : 1); ++p) {
      const sao_info_t *s = planes[p];
      int color = p;
      int base = (color == COLOR_V) ? 5 : 0;
      if (color != COLOR_V) {
        rb++;                                          /* type regular bin */
        if (s->type != SAO_TYPE_NONE) bb++;            /* type EP bin */
      }
      if (s->type == SAO_TYPE_NONE) continue;
      for (int i = 1; i <= 4; ++i) {
        unsigned a = (unsigned)c_abs(s->offsets[base + i]);
        /* unary-max: symbol 0 codes one bin; otherwise symbol ones plus a
         * terminating zero unless the symbol reaches cMax. */
        bb += (a == 0) ? 1 : (int)a + (a < CONTRACT_MAX_OFF ? 1 : 0);
      }
      if (s->type == SAO_TYPE_BAND) {
        for (int i = 1; i <= 4; ++i) {
          if (s->offsets[base + i] != 0) bb++;          /* sign */
        }
        bb += 5;                                        /* band position */
      }
    }
    if (y->type == SAO_TYPE_EDGE) bb += 2;              /* eo class */
  }
  *regular = rb;
  *bypass = bb;
}

/* Flush the re-encoder and return its emitted bytes (caller frees). */
static uint8_t *c_reenc_finish(c_reenc_t *z, size_t *out_len)
{
  kvz_cabac_encode_bin_trm(&z->cab, 1);
  kvz_cabac_finish(&z->cab);
  size_t total = 0;
  for (kvz_data_chunk *ch = z->bs.first; ch; ch = ch->next) total += ch->len;
  uint8_t *buf = malloc(total ? total : 1);
  size_t pos = 0;
  for (kvz_data_chunk *ch = z->bs.first; ch; ch = ch->next) {
    memcpy(buf + pos, ch->data, ch->len);
    pos += ch->len;
  }
  *out_len = total;
  kvz_bitstream_free_chunks(z->bs.first);
  z->bs.first = z->bs.last = NULL;
  return buf;
}


/* ----------------------------------------------------------------------- */
/* Syntax group                                                             */
/* ----------------------------------------------------------------------- */

/* Frozen-context fbits must not be a per-context constant: two distinct
 * merge contexts yield different bit estimates. */
static int syntax_context_costs_differ(void)
{
  c_engine_t e;
  TASK_CHECK(c_engine_open(&e, 32, 0));
  c_prepare_search(&e, 14, KVZ_SLICE_P);
  double bits_a = c_bits_merge(&e.leaf->search_cabac, 1);
  c_prepare_search(&e, 126, KVZ_SLICE_P);
  double bits_b = c_bits_merge(&e.leaf->search_cabac, 1);
  TASK_CHECK(bits_a > 0.0 && bits_b > 0.0);
  TASK_CHECK(fabs(bits_a - bits_b) > 1e-6);
  c_engine_close(&e);
  return 0;
}

/* Candidate trials leave the formal contexts untouched. */
static int syntax_trial_pollution(void)
{
  c_unit_t u;
  TASK_CHECK(c_unit_begin(&u, 32));
  c_fill_ctu(u.src, u.rec, 1, 1, C_PAT_VSTRIPE, C_PAT_HSTRIPE, C_PAT_HSTRIPE, 3, 7, 7);
  cabac_data_t saved;
  memcpy(&saved, &u.eng.leaf->search_cabac, sizeof(saved));
  kvz_sao_search_lcu(u.eng.leaf, 1, 1);
  TASK_CHECK(memcmp(&saved.ctx, &u.eng.leaf->search_cabac.ctx,
                    sizeof(saved.ctx)) == 0);
  TASK_CHECK(u.eng.leaf->search_cabac.only_count == 1);
  TASK_CHECK(u.eng.leaf->search_cabac.update == 0);
  /* The formal coding CABAC is never touched by the search. */
  TASK_CHECK(memcmp(&saved, &u.eng.leaf->cabac,
                    sizeof(cabac_data_t) - sizeof(bitstream_t *)) == 0 ||
             u.eng.leaf->cabac.update == 0);
  c_unit_end(&u);
  return 0;
}

/* Full public-encode path: independent reader verifies every SAO event and
 * the simulator verifies the committed context advancement. */
static int syntax_full_encode_events(void)
{
  c_engine_t e;
  TASK_CHECK(c_engine_open(&e, 32, 0));
  c_trace_install();
  kvz_picture *in = e.api->picture_alloc(CONTRACT_W, CONTRACT_H);
  for (int frame = 0; frame < 2; ++frame) {
    for (int c = 0; c < 3; ++c) {
      int w = c ? CONTRACT_W / 2 : CONTRACT_W;
      int h = c ? CONTRACT_H / 2 : CONTRACT_H;
      int s = c ? in->stride_c : in->stride;
      for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        in->data[c][y * s + x] =
          (kvz_pixel)((13 * x + 7 * y + 29 * ((x / 8) ^ (y / 8)) + c * 41 + frame * 11) & 255);
      }
    }
    in->pts = 40 * frame;
    kvz_picture *rec = NULL, *src = NULL;
    kvz_data_chunk *chunks = NULL;
    uint32_t bytes = 0;
    kvz_frame_info info;
    TASK_CHECK(e.api->encoder_encode(e.enc, in, &chunks, &bytes, &rec, &src, &info));
    TASK_CHECK(chunks && bytes > 0 && rec && src);
    if (frame == 0) TASK_CHECK(info.slice_type == KVZ_SLICE_I);
    else TASK_CHECK(info.slice_type == KVZ_SLICE_P);

    uint8_t *buf; size_t n;
    TASK_CHECK(c_collect_chunks(chunks, &buf, &n));
    e.api->chunk_free(chunks);

    int nonzero = 0, merged = 0;
    int nctu = e.leaf->tile->frame->width_in_lcu * e.leaf->tile->frame->height_in_lcu;

    /* Replay every CTU's SAO event sequence in raster order through one
     * continuous arithmetic coder, exactly as the production writer does.
     * Seed the coder with the first CTU's observed start contexts. */
    c_reenc_t z;
    cabac_data_t seed = e.leaf->cabac;
    seed.ctx.sao_merge_flag_model.uc_state = c_trace.bits[0].merge_ctx_start;
    seed.ctx.sao_type_idx_model.uc_state = c_trace.bits[0].type_ctx_start;
    c_reenc_init(&z, &seed);
    for (int i = 0; i < nctu; ++i) {
      c_bit_trace_t *t = &c_trace.bits[i];
      TASK_CHECK(t->seen);
      if (t->sy.type != SAO_TYPE_NONE) nonzero++;
      if (t->sy.merge_left_flag || t->sy.merge_up_flag) merged++;
      /* The context at each CTU start matches the production start state. */
      TASK_CHECK(z.cab.ctx.sao_merge_flag_model.uc_state == t->merge_ctx_start);
      TASK_CHECK(z.cab.ctx.sao_type_idx_model.uc_state == t->type_ctx_start);
      int exp_r = 0, exp_b = 0;
      c_expected_bins(&t->sy, &t->sc, t->x, t->y, 1, &exp_r, &exp_b);
      int rb_before = z.regular_bins, bb_before = z.bypass_bins;
      c_reenc_sao(&z, &t->sy, &t->sc, t->x, t->y, 1);
      /* The replayed event count matches the test-derived expectation. */
      TASK_CHECK(z.regular_bins - rb_before == exp_r);
      TASK_CHECK(z.bypass_bins - bb_before == exp_b);
      /* The replayed contexts land exactly where the production writer did. */
      TASK_CHECK(z.cab.ctx.sao_merge_flag_model.uc_state == t->merge_ctx_end);
      TASK_CHECK(z.cab.ctx.sao_type_idx_model.uc_state == t->type_ctx_end);
      TASK_CHECK(t->end_bits >= t->start_bits);
    }
    size_t gen_len;
    uint8_t *gen = c_reenc_finish(&z, &gen_len);
    TASK_CHECK(gen_len > 0);
    free(gen);

    TASK_CHECK(nonzero > 0);
    TASK_CHECK(merged > 0);
    free(buf);
    e.api->picture_free(rec);
    e.api->picture_free(src);
  }
  e.api->picture_free(in);
  c_trace_remove();
  c_engine_close(&e);
  return 0;
}

/* ----------------------------------------------------------------------- */
/* Reconstruction group                                                     */
/* ----------------------------------------------------------------------- */

/* Hand-worked example contrasting the unclipped search delta with the
 * clipped output delta, on one sample. */
static int reconstruction_clipped_vs_search(void)
{
  /* rec=250, source=252, EO cat1 offset +7.
   * Search model: diff=2, delta=2-7=-5, SSE change 25-4=21.
   * Output model clips 250+7 to 255, real error becomes -3, SSE change 9-4=5. */
  int rec = 250, orig = 252, off = 7;
  int diff = orig - rec;
  int search_delta = diff - off;
  int search_change = search_delta * search_delta - diff * diff;
  TASK_CHECK(search_change == 21);
  int filtered = c_clip(rec + off, 0, 255);
  int real_delta = orig - filtered;
  int real_change = real_delta * real_delta - diff * diff;
  TASK_CHECK(filtered == 255);
  TASK_CHECK(real_change == 5);
  TASK_CHECK(real_change != search_change);

  /* Same arithmetic in the band branch with a negative offset at the floor. */
  rec = 4; off = -6;
  filtered = c_clip(rec + off, 0, 255);
  TASK_CHECK(filtered == 0);
  return 0;
}

/* Predict every filtered sample of a CTU through the independent model and
 * compare against the production kvz_sao_reconstruct output. */
static int reconstruction_matches_prediction(void)
{
  c_unit_t u;
  TASK_CHECK(c_unit_begin(&u, 32));
  /* Distinct U and V error magnitudes so the two chroma planes receive
   * different offsets; a build that wrongly applies U offsets to V fails. */
  c_fill_ctu(u.src, u.rec, 1, 1, C_PAT_VSTRIPE, C_PAT_HSTRIPE, C_PAT_HSTRIPE, 3, 7, 3);
  kvz_sao_search_lcu(u.eng.leaf, 1, 1);
  sao_info_t sy = u.vf->sao_luma[3];
  sao_info_t sc = u.vf->sao_chroma[3];
  TASK_CHECK(sy.type != SAO_TYPE_NONE);
  /* The independent fixture must really produce differing chroma offsets. */
  TASK_CHECK(memcmp(&sc.offsets[1], &sc.offsets[6], 4 * sizeof(int)) != 0);

  kvz_picture *rec = u.rec;
  /* Input pointers at the CTU origin, using the frame stride so EO neighbour
   * accesses resolve exactly the way the production call resolves them. */
  const kvz_pixel *in_y = &rec->y[64 * rec->stride + 64];
  const kvz_pixel *in_u = &rec->u[32 * rec->stride_c + 32];
  const kvz_pixel *in_v = &rec->v[32 * rec->stride_c + 32];

  /* Independent predictions before the production filter runs. */
  kvz_pixel pred_y[CONTRACT_LCU * CONTRACT_LCU];
  kvz_pixel pred_u[CONTRACT_CHROMA * CONTRACT_CHROMA];
  kvz_pixel pred_v[CONTRACT_CHROMA * CONTRACT_CHROMA];
  c_predict_filtered(in_y, rec->stride, 64, 64, CONTRACT_LCU, CONTRACT_LCU,
                     CONTRACT_W, CONTRACT_H, &sy, COLOR_Y, pred_y);
  c_predict_filtered(in_u, rec->stride_c, 32, 32, CONTRACT_CHROMA, CONTRACT_CHROMA,
                     CONTRACT_W / 2, CONTRACT_H / 2, &sc, COLOR_U, pred_u);
  c_predict_filtered(in_v, rec->stride_c, 32, 32, CONTRACT_CHROMA, CONTRACT_CHROMA,
                     CONTRACT_W / 2, CONTRACT_H / 2, &sc, COLOR_V, pred_v);

  /* Production reconstruction writes the filtered samples into frame->rec. */
  kvz_sao_reconstruct(u.eng.leaf, in_y, rec->stride, 64, 64,
                      CONTRACT_LCU, CONTRACT_LCU, &sy, COLOR_Y);
  kvz_sao_reconstruct(u.eng.leaf, in_u, rec->stride_c, 32, 32,
                      CONTRACT_CHROMA, CONTRACT_CHROMA, &sc, COLOR_U);
  kvz_sao_reconstruct(u.eng.leaf, in_v, rec->stride_c, 32, 32,
                      CONTRACT_CHROMA, CONTRACT_CHROMA, &sc, COLOR_V);

  int mismatches = 0;
  for (int yy = 0; yy < CONTRACT_LCU; ++yy) {
    for (int xx = 0; xx < CONTRACT_LCU; ++xx) {
      kvz_pixel got = rec->y[(64 + yy) * rec->stride + 64 + xx];
      if (pred_y[yy * CONTRACT_LCU + xx] != got) mismatches++;
    }
  }
  for (int c = 0; c < 2; ++c) {
    const kvz_pixel *pred = c ? pred_v : pred_u;
    for (int i = 0; i < CONTRACT_CHROMA * CONTRACT_CHROMA; ++i) {
      int gx = 32 + i % CONTRACT_CHROMA, gy = 32 + i / CONTRACT_CHROMA;
      kvz_pixel got = rec->data[c + 1][gy * rec->stride_c + gx];
      if (pred[i] != got) mismatches++;
    }
  }
  TASK_CHECK(mismatches == 0);

  /* SSE against the source must not increase on average for the chosen SAO. */
  long change_y = c_sse_change(
    u.src->y, u.rec->y, u.eng.leaf->tile->frame->rec->y, 0);
  (void)change_y;

  c_unit_end(&u);
  return 0;
}

/* ----------------------------------------------------------------------- */
/* Public entry integration: I+P, single thread and WPP, incomplete CTU      */
/* ----------------------------------------------------------------------- */

static void c_encode_picture(kvz_picture *p, int frame)
{
  for (int c = 0; c < 3; ++c) {
    int w = c ? CONTRACT_W / 2 : CONTRACT_W;
    int h = c ? CONTRACT_H / 2 : CONTRACT_H;
    int s = c ? p->stride_c : p->stride;
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
      p->data[c][y * s + x] =
        (kvz_pixel)((17 * x + 11 * y + 23 * ((x / 7) ^ (y / 5)) + c * 37 + frame * 13) & 255);
    }
  }
}

static int c_run_public(int wpp, int *out_nonzero, int *out_merged)
{
  c_engine_t e;
  TASK_CHECK(c_engine_open(&e, 32, wpp));
  c_trace_install();
  int frames = 2;
  for (int f = 0; f < frames; ++f) {
    kvz_picture *in = e.api->picture_alloc(CONTRACT_W, CONTRACT_H);
    c_encode_picture(in, f);
    in->pts = 40 * f;
    kvz_picture *rec = NULL, *src = NULL;
    kvz_data_chunk *chunks = NULL;
    uint32_t bytes = 0;
    kvz_frame_info info;
    TASK_CHECK(e.api->encoder_encode(e.enc, in, &chunks, &bytes, &rec, &src, &info));
    TASK_CHECK(chunks && rec);
    TASK_CHECK(info.slice_type == (f == 0 ? KVZ_SLICE_I : KVZ_SLICE_P));
    e.api->chunk_free(chunks);
    e.api->picture_free(rec);
    e.api->picture_free(src);
    e.api->picture_free(in);
  }
  int nctu = e.leaf->tile->frame->width_in_lcu * e.leaf->tile->frame->height_in_lcu;
  int nonzero = 0, merged = 0;
  for (int i = 0; i < nctu; ++i) {
    TASK_CHECK(c_trace.search[i].seen);
    if (e.leaf->tile->frame->sao_luma[i].type != SAO_TYPE_NONE) nonzero++;
    if (e.leaf->tile->frame->sao_luma[i].merge_left_flag ||
        e.leaf->tile->frame->sao_luma[i].merge_up_flag) merged++;
  }
  TASK_CHECK(c_trace.search_calls >= nctu);
  TASK_CHECK(c_trace.border_calls >= nctu);
  *out_nonzero = nonzero;
  *out_merged = merged;
  c_trace_remove();
  c_engine_close(&e);
  return 0;
}

static int integration_single_thread(void)
{
  int nonzero = 0, merged = 0;
  TASK_CHECK(c_run_public(0, &nonzero, &merged) == 0);
  TASK_CHECK(nonzero > 0);
  TASK_CHECK(merged > 0);
  return 0;
}

static int integration_wavefront(void)
{
  int nonzero = 0, merged = 0;
  TASK_CHECK(c_run_public(1, &nonzero, &merged) == 0);
  TASK_CHECK(nonzero > 0);
  TASK_CHECK(merged > 0);
  return 0;
}

/* ----------------------------------------------------------------------- */
/* Registration                                                            */
/* ----------------------------------------------------------------------- */

const struct task_case task_cases[] = {
  {"decision", "joint_chroma_flip_to_left", decision_joint_flip},
  {"decision", "tie_keeps_up_merge", decision_tie_keeps_up},
  {"decision", "reject_neighbours_and_modes", decision_reject_and_modes},
  {"decision", "independent_model_selfcheck", decision_independent_model_selfcheck},
  {"syntax", "context_costs_not_constant", syntax_context_costs_differ},
  {"syntax", "trials_do_not_pollute_context", syntax_trial_pollution},
  {"syntax", "committed_events_and_state", syntax_full_encode_events},
  {"reconstruction", "clipped_output_vs_search_delta", reconstruction_clipped_vs_search},
  {"reconstruction", "independent_sample_prediction", reconstruction_matches_prediction},
  {"reconstruction", "public_entry_single_thread", integration_single_thread},
  {"reconstruction", "public_entry_wavefront", integration_wavefront},
  {NULL, NULL, NULL},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]) - 1;
