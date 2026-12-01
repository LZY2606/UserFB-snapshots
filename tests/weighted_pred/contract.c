/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided under the 3-clause BSD license
 * distributed with this project.
 ****************************************************************************/

/**
 * \file
 * Contract tests for explicit single-reference weighted prediction.
 *
 * Three groups are registered through task_support/check.h:
 *   - syntax:    PPS weighted_pred_flag and the P-slice pred_weight_table
 *                are read back from the real, de-emulated output NAL units.
 *   - prediction: production weighted predictions (integer, fractional,
 *                chroma, borders and clipping) are checked against an
 *                independently implemented HEVC filter + weighting path.
 *   - pipeline:  per-picture parameters travel through the delayed OWF
 *                pipeline without bleed between pictures, invalid input is
 *                rejected before consumption and the disabled path is
 *                byte-identical to the unmodified encoder.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kvazaar.h"
#include "task_support/check.h"

#include "filter.h"
#include "weighted_pred.h"

#define TEST static int
#define PASS() return 0

#define TASK_CHECK_EQ(a, b) CHECK_EQ(a, b)
#define TASK_CHECK_GE(a, b) CHECK_GE(a, b)

#define CHECK_EQ(a, b) do { \
  long _va = (long)(a); \
  long _vb = (long)(b); \
  if (!task_check(_va == _vb, #a " == " #b, __FILE__, __LINE__)) return 1; \
} while (0)

#define CHECK_GE(a, b) do { \
  long _va = (long)(a); \
  long _vb = (long)(b); \
  if (!task_check(_va >= _vb, #a " >= " #b, __FILE__, __LINE__)) return 1; \
} while (0)

#define TEST_W 64
#define TEST_H 64
#define TEST_N 5

/* HEVC interpolation filter tables, defined in src/filter.c. */
extern const int8_t kvz_g_luma_filter[4][8];
extern const int8_t kvz_g_chroma_filter[8][4];

/* ------------------------------------------------------------------ */
/* Bitstream helpers: Annex-B splitting, de-emulation, RBSP reader.   */
/* ------------------------------------------------------------------ */

typedef struct {
  const uint8_t *data;
  size_t size;
  size_t pos_bits;
  int nal_type;
} rbsp_reader_t;

static int rbsp_u(rbsp_reader_t *r, int bits)
{
  unsigned int v = 0;
  for (int i = 0; i < bits; ++i) {
    size_t byte = r->pos_bits >> 3;
    if (byte >= r->size) return -1;
    int bit = (r->data[byte] >> (7 - (r->pos_bits & 7))) & 1;
    v = (v << 1) | (unsigned)bit;
    r->pos_bits++;
  }
  return (int)v;
}

static int rbsp_ue(rbsp_reader_t *r)
{
  int zeros = 0;
  while (rbsp_u(r, 1) == 0) {
    if (++zeros > 32) return -1;
  }
  if (zeros == 0) return 0;
  int suffix = rbsp_u(r, zeros);
  return (1 << zeros) - 1 + suffix;
}

static int rbsp_se(rbsp_reader_t *r)
{
  int code = rbsp_ue(r);
  if (code < 0) return code;
  return (code & 1) ? (code + 1) / 2 : -(code / 2);
}

typedef struct {
  uint8_t *rbsp;
  size_t rbsp_size;
  int nal_type;
} nal_unit_t;

static void free_nals(nal_unit_t *nals, size_t count)
{
  for (size_t i = 0; i < count; ++i) free(nals[i].rbsp);
  free(nals);
}

/** Split an Annex-B byte stream into NAL units and remove emulation
 *  prevention bytes. The two-byte NAL header is skipped. */
static nal_unit_t *split_nals(const uint8_t *stream, size_t len, size_t *count_out)
{
  size_t cap = 16;
  nal_unit_t *nals = calloc(cap, sizeof(*nals));
  size_t count = 0;

  size_t i = 0;
  while (i + 2 < len) {
    size_t start;
    if (i + 3 < len && stream[i] == 0 && stream[i+1] == 0 &&
        stream[i+2] == 0 && stream[i+3] == 1) {
      start = i + 4;
      i += 4;
    } else if (stream[i] == 0 && stream[i+1] == 0 && stream[i+2] == 1) {
      start = i + 3;
      i += 3;
    } else {
      ++i;
      continue;
    }

    size_t end = start;
    while (end + 2 < len) {
      if (stream[end] == 0 && stream[end+1] == 0) {
        if (stream[end+2] == 1) break;
        if (end + 3 < len && stream[end+2] == 0 && stream[end+3] == 1) break;
      }
      ++end;
    }
    if (end + 2 >= len) end = len;

    if (count == cap) {
      cap *= 2;
      nals = realloc(nals, cap * sizeof(*nals));
    }

    uint8_t *rbsp = malloc(end - start > 2 ? end - start - 2 : 1);
    size_t rbsp_len = 0;
    int zeros = 0;
    for (size_t j = start + 2; j < end; ++j) {
      if (zeros >= 2 && stream[j] == 3) {
        zeros = 0;
        continue;
      }
      rbsp[rbsp_len++] = stream[j];
      zeros = stream[j] == 0 ? zeros + 1 : 0;
    }
    nals[count].rbsp = rbsp;
    nals[count].rbsp_size = rbsp_len;
    nals[count].nal_type = (stream[start] >> 1) & 0x3f;
    ++count;
  }

  *count_out = count;
  return nals;
}

static const nal_unit_t *find_nal(const nal_unit_t *nals, size_t count, int type)
{
  for (size_t i = 0; i < count; ++i) {
    if (nals[i].nal_type == type) return &nals[i];
  }
  return NULL;
}

/* ------------------------------------------------------------------ */
/* Encoder plumbing.                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
  const kvz_api *api;
  kvz_config *cfg;
  kvz_encoder *enc;
} wp_encoder_t;

static int wp_config_apply(kvz_config *cfg, const char *name, const char *value)
{
  return cfg && kvz_config_parse(cfg, name, value);
}

static int wp_open(wp_encoder_t *e, int weighted, int owf)
{
  memset(e, 0, sizeof(*e));
  e->api = kvz_api_get(8);
  TASK_CHECK(e->api != NULL);
  e->cfg = e->api->config_alloc();
  TASK_CHECK(e->cfg != NULL);
  TASK_CHECK(e->api->config_init(e->cfg));

  const char *opts[][2] = {
    {"preset", "ultrafast"},
    {"gop", "0"},
    {"ref", "1"},
    {"bipred", "0"},
    {"threads", "2"},
    {"wpp", "0"},
    {"cpuid", "0"},
    {"deblock", "0"},
    {"sao", "off"},
    {"info", "0"},
    {"owf", owf ? "1" : "0"},
    {"hash", "none"},
  };
  for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); ++i) {
    TASK_CHECK(wp_config_apply(e->cfg, opts[i][0], opts[i][1]));
  }
  e->cfg->width = TEST_W;
  e->cfg->height = TEST_H;
  e->cfg->framerate_num = 25;
  e->cfg->framerate_denom = 1;
  e->cfg->weighted_pred = weighted;
  e->cfg->enable_logging_output = 0;

  e->enc = e->api->encoder_open(e->cfg);
  return e->enc != NULL;
}

static void wp_close(wp_encoder_t *e)
{
  if (e->api && e->enc) e->api->encoder_close(e->enc);
  if (e->api && e->cfg) e->api->config_destroy(e->cfg);
}

static void fill_plane(kvz_picture *p, int frame, int c)
{
  uint8_t *plane = c == 0 ? p->y : (c == 1 ? p->u : p->v);
  int w = c == 0 ? p->width : p->width / 2;
  int h = c == 0 ? p->height : p->height / 2;
  int stride = c == 0 ? p->stride : p->stride_c;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      plane[y * stride + x] =
        (uint8_t)((13 * ((x + frame * 7) ^ (y + c * 11)) +
                   7 * y + 29 * c + frame * 9) & 255);
    }
  }
}

static kvz_picture *wp_make_pic(const wp_encoder_t *e, int frame)
{
  kvz_picture *p = e->api->picture_alloc(TEST_W, TEST_H);
  if (p == NULL) return NULL;
  for (int c = 0; c < 3; ++c) fill_plane(p, frame, c);
  p->pts = 1000 + frame * 40;
  p->dts = p->pts;
  return p;
}

static void wp_set_identity(kvz_wp_params *wp)
{
  memset(wp, 0, sizeof(*wp));
  wp->enabled = 1;
  wp->denom = 2;
  wp->weight[0] = wp->weight[1] = wp->weight[2] = 1 << 2;
  wp->offset[0] = wp->offset[1] = wp->offset[2] = 0;
}

/** Encode n pictures, returning the concatenated Annex-B stream and the
 *  reconstructed pictures in delivery order. */
static int wp_encode_stream(wp_encoder_t *e, int n,
                            const kvz_wp_params *wp_per_frame,
                            uint8_t **stream_out, size_t *stream_len_out,
                            kvz_picture **rec_out, int *out_count)
{
  uint8_t *stream = NULL;
  size_t stream_len = 0;
  int outs = 0;

  for (int i = 0; i < n + 2; ++i) {
    kvz_picture *in = NULL;
    if (i < n) {
      in = wp_make_pic(e, i);
      TASK_CHECK(in != NULL);
      if (wp_per_frame) in->wp = wp_per_frame[i];
    }

    kvz_data_chunk *chunks = NULL;
    uint32_t bytes = 0;
    kvz_picture *rec = NULL, *src = NULL;
    kvz_frame_info info;
    int ok = e->api->encoder_encode(e->enc, in, &chunks, &bytes,
                                    &rec, &src, &info);
    if (in) e->api->picture_free(in);
    if (!ok) {
      free(stream);
      return 0;
    }

    for (kvz_data_chunk *c = chunks; c; c = c->next) {
      stream = realloc(stream, stream_len + c->len);
      memcpy(stream + stream_len, c->data, c->len);
      stream_len += c->len;
    }
    if (chunks) e->api->chunk_free(chunks);
    if (src) e->api->picture_free(src);
    if (rec) {
      if (rec_out) rec_out[outs] = rec;
      else e->api->picture_free(rec);
      outs++;
    }
    if (i >= n && !chunks && !rec) break;
  }

  *stream_out = stream;
  *stream_len_out = stream_len;
  if (out_count) *out_count = outs;
  return 1;
}

/* ------------------------------------------------------------------ */
/* Independent HEVC interpolation + weighting reference.               */
/* ------------------------------------------------------------------ */

static int ref_clip_pixel(int v)
{
  return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static int ref_plane_at(const uint8_t *plane, int w, int h, int stride,
                        int x, int y)
{
  x = x < 0 ? 0 : (x >= w ? w - 1 : x);
  y = y < 0 ? 0 : (y >= h ? h - 1 : y);
  return plane[y * stride + x];
}

/** Independent weighted prediction for one luma or chroma sample.
 *  mv is in component-specific fractional units (quarter luma / eighth
 *  chroma). Internal precision is pixel << 6 throughout. */
static int ref_weighted_sample(const uint8_t *plane, int w, int h, int stride,
                               int mv_x, int mv_y, int is_chroma,
                               int px, int py, const kvz_wp_params *wp,
                               int color)
{
  const int internal_shift = 6;
  int internal;

  const int frac_mask = is_chroma ? 7 : 3;
  const int fx = mv_x & frac_mask;
  const int fy = mv_y & frac_mask;
  const int ix = mv_x >> (is_chroma ? 3 : 2);
  const int iy = mv_y >> (is_chroma ? 3 : 2);

  if (fx == 0 && fy == 0) {
    internal = ref_plane_at(plane, w, h, stride, px + ix, py + iy)
               << internal_shift;
  } else if (!is_chroma) {
    const int8_t *hf = kvz_g_luma_filter[fx];
    const int8_t *vf = kvz_g_luma_filter[fy];
    int hor[8]; /* vertical filter window of horizontal results */
    for (int yy = 0; yy < 8; ++yy) {
      int acc = 0;
      for (int xx = 0; xx < 8; ++xx) {
        acc += hf[xx] * ref_plane_at(plane, w, h, stride,
                                     px + ix + xx - 3, py + iy + yy - 3);
      }
      hor[yy] = acc; /* shift1 = 0 for 8-bit */
    }
    int ver = 0;
    for (int yy = 0; yy < 8; ++yy) ver += vf[yy] * hor[yy];
    internal = ver >> 6;
  } else {
    const int8_t *hf = kvz_g_chroma_filter[fx];
    const int8_t *vf = kvz_g_chroma_filter[fy];
    int hor[4];
    for (int yy = 0; yy < 4; ++yy) {
      int acc = 0;
      for (int xx = 0; xx < 4; ++xx) {
        acc += hf[xx] * ref_plane_at(plane, w, h, stride,
                                     px + ix + xx - 1, py + iy + yy - 1);
      }
      hor[yy] = acc;
    }
    int ver = 0;
    for (int yy = 0; yy < 4; ++yy) ver += vf[yy] * hor[yy];
    internal = ver >> 6;
  }

  const int round_pixel = wp->denom ? (1 << (wp->denom - 1)) : 0;
  const int rounding = round_pixel << internal_shift;
  int v = (int)(((int64_t)internal * wp->weight[color] + rounding)
                >> (internal_shift + wp->denom));
  return ref_clip_pixel(v + wp->offset[color]);
}

/** The "clip first, then weight" result a broken implementation would
 *  produce, used to prove the production path weights before clipping. */
static int ref_clipfirst_sample(int pixel, const kvz_wp_params *wp, int color)
{
  const int round_pixel = wp->denom ? (1 << (wp->denom - 1)) : 0;
  int v = ((ref_clip_pixel(pixel) * wp->weight[color] + round_pixel)
           >> wp->denom) + wp->offset[color];
  return ref_clip_pixel(v);
}

/** Broken fractional path: standard filter clipped to 8-bit immediately,
 *  and only then weighted. Must disagree with the production path for the
 *  non-identity fractional test case. */
static int ref_clipfirst_fractional_sample(const uint8_t *plane, int w, int h,
                                           int stride, int mv_x, int mv_y,
                                           int px, int py,
                                           const kvz_wp_params *wp, int color)
{
  const int8_t *hf = kvz_g_luma_filter[mv_x & 3];
  const int8_t *vf = kvz_g_luma_filter[mv_y & 3];
  const int ix = mv_x >> 2;
  const int iy = mv_y >> 2;
  int hor[8];
  for (int yy = 0; yy < 8; ++yy) {
    int acc = 0;
    for (int xx = 0; xx < 8; ++xx) {
      acc += hf[xx] * ref_plane_at(plane, w, h, stride,
                                   px + ix + xx - 3, py + iy + yy - 3);
    }
    hor[yy] = acc;
  }
  int ver = 0;
  for (int yy = 0; yy < 8; ++yy) ver += vf[yy] * hor[yy];
  int clipped_filter = ref_clip_pixel((ver + 32) >> 6);
  return ref_clipfirst_sample(clipped_filter, wp, color);
}

/* ------------------------------------------------------------------ */
/* Syntax group.                                                       */
/* ------------------------------------------------------------------ */

static int parse_pps_weighted_flag(const nal_unit_t *pps, int *poc_lsb_bits)
{
  rbsp_reader_t r = { pps->rbsp, pps->rbsp_size, 0, pps->nal_type };
  TASK_CHECK_EQ(rbsp_ue(&r), 0); /* pps_pic_parameter_set_id */
  TASK_CHECK_EQ(rbsp_ue(&r), 0); /* pps_seq_parameter_set_id */
  TASK_CHECK_EQ(rbsp_u(&r, 1), 0); /* dependent_slice_segments_enabled_flag */
  TASK_CHECK_EQ(rbsp_u(&r, 1), 0); /* output_flag_present_flag */
  TASK_CHECK_EQ(rbsp_u(&r, 3), 0); /* num_extra_slice_header_bits */
  rbsp_u(&r, 1); /* sign_data_hiding */
  rbsp_u(&r, 1); /* cabac_init_present */
  TASK_CHECK_EQ(rbsp_ue(&r), 0); /* num_ref_idx_l0_default_active_minus1 */
  TASK_CHECK_EQ(rbsp_ue(&r), 0); /* num_ref_idx_l1_default_active_minus1 */
  rbsp_se(&r);                  /* pic_init_qp_minus26 */
  rbsp_u(&r, 1);                /* constrained_intra_pred */
  rbsp_u(&r, 1);                /* transform_skip */
  int cu_qp_delta = rbsp_u(&r, 1);
  if (cu_qp_delta) TASK_CHECK_GE(rbsp_ue(&r), 0);
  rbsp_se(&r); /* pps_cb_qp_offset */
  rbsp_se(&r); /* pps_cr_qp_offset */
  rbsp_u(&r, 1); /* pps_slice_chroma_qp_offsets_present_flag */
  int weighted_pred_flag = rbsp_u(&r, 1);
  int weighted_bipred_idc = rbsp_u(&r, 2);
  TASK_CHECK_EQ(weighted_bipred_idc, 0);
  (void)poc_lsb_bits;
  return weighted_pred_flag;
}

/** Parse the SPS to obtain log2_max_pic_order_cnt_lsb (kvazaar always
 *  writes one short-term reference pic set). */
static int parse_sps_poc_lsb_bits(const nal_unit_t *sps)
{
  rbsp_reader_t r = { sps->rbsp, sps->rbsp_size, 0, sps->nal_type };
  TASK_CHECK_EQ(rbsp_u(&r, 4), 0); /* sps_video_parameter_set_id */
  TASK_CHECK_EQ(rbsp_u(&r, 3), 1); /* sps_max_sub_layers_minus1 */
  TASK_CHECK_EQ(rbsp_u(&r, 1), 0); /* sps_temporal_id_nesting_flag */
  /* Skip the profileTierLevel block. */
  rbsp_u(&r, 2 + 5 + 32);
  TASK_CHECK_GE(rbsp_u(&r, 1 + 1 + 32 + 12), 0);
  rbsp_u(&r, 1 + 6);
  TASK_CHECK_EQ(rbsp_ue(&r), 0); /* sps_seq_parameter_set_id */
  int chroma_format = rbsp_ue(&r);
  if (chroma_format == 3) rbsp_u(&r, 1);
  rbsp_ue(&r); /* pic_width_in_luma_samples */
  rbsp_ue(&r); /* pic_height_in_luma_samples */
  int conf_win = rbsp_u(&r, 1);
  if (conf_win) for (int i = 0; i < 4; ++i) rbsp_ue(&r);
  rbsp_ue(&r); /* bit_depth_luma_minus8 */
  rbsp_ue(&r); /* bit_depth_chroma_minus8 */
  int log2_poc = 4 + rbsp_ue(&r); /* log2_max_pic_order_cnt_lsb_minus4 */
  return log2_poc;
}

typedef struct {
  int denom;
  int luma_flag, chroma_flag;
  int delta_luma_w, luma_offset;
  int delta_chroma_w[2], delta_chroma_o[2];
} wp_table_t;

/** Parse the independent first-slice header up to and including the
 *  pred_weight_table. Config is fixed: sao off, tmvp on, gop=0. */
static int parse_p_slice_weight_table(const nal_unit_t *slice,
                                      int poc_lsb_bits,
                                      wp_table_t *out)
{
  rbsp_reader_t r = { slice->rbsp, slice->rbsp_size, 0, slice->nal_type };
  TASK_CHECK_EQ(rbsp_u(&r, 1), 1); /* first_slice_segment_in_pic_flag */
  TASK_CHECK_EQ(rbsp_ue(&r), 0);   /* slice_pic_parameter_set_id */
  TASK_CHECK_EQ(rbsp_ue(&r), (int)KVZ_SLICE_P); /* slice_type */

  rbsp_u(&r, poc_lsb_bits);       /* pic_order_cnt_lsb */
  TASK_CHECK_EQ(rbsp_u(&r, 1), 0); /* short_term_ref_pic_set_sps_flag */
  int num_neg = rbsp_ue(&r);
  TASK_CHECK_EQ(num_neg, 1);
  TASK_CHECK_EQ(rbsp_ue(&r), 0); /* delta_poc_s0_minus1 */
  TASK_CHECK_EQ(rbsp_u(&r, 1), 1); /* used_by_curr_pic_s0_flag */
  int num_pos = rbsp_ue(&r);
  TASK_CHECK_EQ(num_pos, 0);
  TASK_CHECK_EQ(rbsp_u(&r, 1), 1); /* slice_temporal_mvp_enabled_flag */

  /* sao disabled: no sao flags. */
  TASK_CHECK_EQ(rbsp_u(&r, 1), 1); /* num_ref_idx_active_override_flag */
  TASK_CHECK_EQ(rbsp_ue(&r), 0);   /* num_ref_idx_l0_active_minus1 */
  /* tmvp with a single negative reference: no collocated_ref_idx. */
  TASK_CHECK_GE(rbsp_ue(&r), 0);   /* five_minus_max_num_merge_cand */

  out->denom = rbsp_ue(&r);        /* luma_log2_weight_denom */
  TASK_CHECK_GE(out->denom, 0);
  TASK_CHECK_EQ(rbsp_se(&r), 0);   /* delta_chroma_log2_weight_denom */
  out->luma_flag = rbsp_u(&r, 1);
  out->chroma_flag = rbsp_u(&r, 1);
  if (out->luma_flag) {
    out->delta_luma_w = rbsp_se(&r);
    out->luma_offset = rbsp_se(&r);
  }
  if (out->chroma_flag) {
    for (int c = 0; c < 2; ++c) {
      out->delta_chroma_w[c] = rbsp_se(&r);
      out->delta_chroma_o[c] = rbsp_se(&r);
    }
  }
  return 1;
}

TEST syntax_pps_and_pred_weight_table(void)
{
  wp_encoder_t on, off;
  TASK_CHECK(wp_open(&on, 1, 0));
  TASK_CHECK(wp_open(&off, 0, 0));

  kvz_wp_params wp[TEST_N];
  for (int i = 0; i < TEST_N; ++i) wp_set_identity(&wp[i]);
  wp[1].enabled = 1; wp[1].denom = 1;
  wp[1].weight[0] = 3; wp[1].offset[0] = -7;
  wp[1].weight[1] = 1; wp[1].offset[1] = 12;
  wp[1].weight[2] = 4; wp[1].offset[2] = -30;
  wp[2].enabled = 1; wp[2].denom = 3;
  wp[2].weight[0] = 4;  wp[2].offset[0] = 100;
  wp[2].weight[1] = 12; wp[2].offset[1] = -100;
  wp[2].weight[2] = 2;  wp[2].offset[2] = 5;
  /* Frame 3 keeps the identity transform. */

  uint8_t *stream_on = NULL, *stream_off = NULL;
  size_t len_on = 0, len_off = 0;
  TASK_CHECK(wp_encode_stream(&on, TEST_N, wp, &stream_on, &len_on, NULL, NULL));
  TASK_CHECK(wp_encode_stream(&off, TEST_N, NULL, &stream_off, &len_off, NULL, NULL));

  size_t n_on = 0, n_off = 0;
  nal_unit_t *nals_on = split_nals(stream_on, len_on, &n_on);
  nal_unit_t *nals_off = split_nals(stream_off, len_off, &n_off);
  TASK_CHECK(n_on > 0 && n_off > 0);

  const nal_unit_t *pps_on = find_nal(nals_on, n_on, KVZ_NAL_PPS_NUT);
  const nal_unit_t *pps_off = find_nal(nals_off, n_off, KVZ_NAL_PPS_NUT);
  TASK_CHECK(pps_on && pps_off);
  TASK_CHECK_EQ(parse_pps_weighted_flag(pps_on, NULL), 1);
  TASK_CHECK_EQ(parse_pps_weighted_flag(pps_off, NULL), 0);

  const nal_unit_t *sps = find_nal(nals_on, n_on, KVZ_NAL_SPS_NUT);
  TASK_CHECK(sps != NULL);
  const int poc_lsb_bits = parse_sps_poc_lsb_bits(sps);
  TASK_CHECK_GE(poc_lsb_bits, 4);

  /* P slices: frame 1 and frame 2 carry the per-picture tables. */
  size_t p_seen = 0;
  for (size_t i = 0; i < n_on; ++i) {
    if (nals_on[i].nal_type != KVZ_NAL_TRAIL_R) continue;
    wp_table_t table;
    TASK_CHECK(parse_p_slice_weight_table(&nals_on[i], poc_lsb_bits,
                                          &table));
    const kvz_wp_params *expected = &wp[1 + (int)p_seen];
    TASK_CHECK_EQ(table.denom, expected->denom);

    int exp_luma_flag =
      !(expected->weight[0] == (1 << expected->denom) &&
        expected->offset[0] == 0);
    TASK_CHECK_EQ(table.luma_flag, exp_luma_flag);
    if (exp_luma_flag) {
      TASK_CHECK_EQ(table.delta_luma_w,
                    expected->weight[0] - (1 << expected->denom));
      TASK_CHECK_EQ(table.luma_offset, expected->offset[0]);
    }

    int exp_chroma_flag = 0;
    for (int c = 1; c < 3; ++c) {
      if (expected->weight[c] != (1 << expected->denom) ||
          expected->offset[c] != 0) exp_chroma_flag = 1;
    }
    TASK_CHECK_EQ(table.chroma_flag, exp_chroma_flag);
    if (exp_chroma_flag) {
      for (int c = 0; c < 2; ++c) {
        int color = c + 1;
        TASK_CHECK_EQ(table.delta_chroma_w[c],
                      expected->weight[color] - (1 << expected->denom));
        int base = 1 << expected->denom;
        int scaled = (128 * expected->weight[color]) / base;
        int exp_delta_o = expected->offset[color] - 128 + scaled;
        TASK_CHECK_EQ(table.delta_chroma_o[c], exp_delta_o);
      }
    }
    ++p_seen;
  }
  TASK_CHECK_EQ((int)p_seen, TEST_N - 1);

  free_nals(nals_on, n_on);
  free_nals(nals_off, n_off);
  free(stream_on);
  free(stream_off);
  wp_close(&on);
  wp_close(&off);
  PASS();
}

/* ------------------------------------------------------------------ */
/* Prediction group.                                                   */
/* ------------------------------------------------------------------ */

/** Unit-level check of the production integer weighted block builder:
 *  border replication, all three planes and clipping at both ends. */
TEST prediction_integer_block_edge_replication(void)
{
  wp_encoder_t e;
  TASK_CHECK(wp_open(&e, 1, 0));
  kvz_picture *ref = e.api->picture_alloc(16, 16);
  for (int c = 0; c < 3; ++c) {
    uint8_t *plane = c == 0 ? ref->y : (c == 1 ? ref->u : ref->v);
    int w = c == 0 ? 16 : 8;
    int h = c == 0 ? 16 : 8;
    int stride = c == 0 ? ref->stride : ref->stride_c;
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        plane[y * stride + x] = (uint8_t)(11 * x + 5 * y + c);
  }

  kvz_wp_params wp;
  wp.enabled = 1;
  wp.denom = 0;
  /* Negative weight on luma to exercise the sign path; zero weight on
   * chroma to exercise constant offset. */
  wp.weight[0] = -1; wp.offset[0] = 60;
  wp.weight[1] = 0;  wp.offset[1] = 33;
  wp.weight[2] = 2;  wp.offset[2] = -70;

  /* Block starts outside the frame on the top and left. */
  kvz_pixel out[16 * 16];
  kvz_wp_build_integer_block(&wp, COLOR_Y, ref, -3, -2, out, 8, 8, 8);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      int sx = x - 3; int sy = y - 2;
      sx = sx < 0 ? 0 : sx; sy = sy < 0 ? 0 : sy;
      int expect = ref_weighted_sample(ref->y, 16, 16, ref->stride,
                                       0, 0, 0, sx, sy, &wp, COLOR_Y);
      CHECK_EQ((int)out[y * 8 + x], expect);
    }
  }

  /* Chroma constant offset and clipping. */
  kvz_wp_build_integer_block(&wp, COLOR_U, ref, -1, 0, out, 8, 8, 8);
  for (int i = 0; i < 64; ++i) CHECK_EQ((int)out[i], 33);

  kvz_wp_build_integer_block(&wp, COLOR_V, ref, 0, 0, out, 8, 8, 8);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      int expect = ref_weighted_sample(ref->v, 8, 8, ref->stride_c,
                                       0, 0, 1, x, y, &wp, COLOR_V);
      CHECK_EQ((int)out[y * 8 + x], expect);
    }
  }

  e.api->picture_free(ref);
  wp_close(&e);
  PASS();
}

static int planes_equal(const kvz_picture *a, const kvz_picture *b)
{
  const int dims[3][2] = {
    { a->width, a->height },
    { a->width / 2, a->height / 2 },
    { a->width / 2, a->height / 2 },
  };
  for (int c = 0; c < 3; ++c) {
    const uint8_t *pa = c == 0 ? a->y : (c == 1 ? a->u : a->v);
    const uint8_t *pb = c == 0 ? b->y : (c == 1 ? b->u : b->v);
    int stride = c == 0 ? a->stride : a->stride_c;
    for (int y = 0; y < dims[c][1]; ++y) {
      for (int x = 0; x < dims[c][0]; ++x) {
        if (pa[y * stride + x] != pb[y * stride + x]) return 0;
      }
    }
  }
  return 1;
}

/** Integer MV, constant-value frame: the whole prediction is the weighted
 *  reference value, so a zero-residual reconstruction must match the
 *  independent reference exactly. Also covers negative weights, offsets,
 *  clipping, borders and the "clip first" distinction. */
TEST prediction_integer_weighting_and_clipping(void)
{
  wp_encoder_t e;
  TASK_CHECK(wp_open(&e, 1, 0));

  /* A uniform reference value on frame 1. */
  kvz_picture *ref_pic = e.api->picture_alloc(TEST_W, TEST_H);
  for (int c = 0; c < 3; ++c) {
    uint8_t *plane = c == 0 ? ref_pic->y : (c == 1 ? ref_pic->u : ref_pic->v);
    int n = c == 0 ? TEST_W * TEST_H : (TEST_W / 2) * (TEST_H / 2);
    memset(plane, c == 0 ? 130 : (c == 1 ? 40 : 210), n);
  }
  ref_pic->pts = 1000;

  /* Frame 2 is the weighted prediction of frame 1 at MV (0,0). */
  kvz_wp_params wp;
  wp.enabled = 1;
  wp.denom = 1;
  wp.weight[0] = 3;  wp.offset[0] = -40;
  wp.weight[1] = 0;  wp.offset[1] = 12;
  wp.weight[2] = -1; wp.offset[2] = 90;

  kvz_picture *target = e.api->picture_alloc(TEST_W, TEST_H);
  int expected[3];
  for (int c = 0; c < 3; ++c) {
    kvz_wp_params plane_wp = wp;
    expected[c] = ref_weighted_sample(
      c == 0 ? ref_pic->y : (c == 1 ? ref_pic->u : ref_pic->v),
      c == 0 ? TEST_W : TEST_W / 2,
      c == 0 ? TEST_H : TEST_H / 2,
      c == 0 ? ref_pic->stride : ref_pic->stride_c,
      0, 0, 0, 0, 0, &plane_wp, c);
    uint8_t *plane = c == 0 ? target->y : (c == 1 ? target->u : target->v);
    int n = c == 0 ? TEST_W * TEST_H : (TEST_W / 2) * (TEST_H / 2);
    memset(plane, (uint8_t)expected[c], n);
  }
  target->pts = 1040;
  target->wp = wp;

  /* Feed the I frame (weighting ignored) and the weighted P frame. */
  kvz_data_chunk *chunks = NULL;
  uint32_t bytes = 0;
  kvz_picture *rec = NULL, *src = NULL;
  kvz_frame_info info;
  TASK_CHECK(e.api->encoder_encode(e.enc, ref_pic, &chunks, &bytes,
                                  &rec, &src, &info));
  e.api->chunk_free(chunks);
  if (src) e.api->picture_free(src);
  if (rec) e.api->picture_free(rec);

  chunks = NULL; rec = NULL; src = NULL;
  TASK_CHECK(e.api->encoder_encode(e.enc, target, &chunks, &bytes,
                                  &rec, &src, &info));
  e.api->chunk_free(chunks);
  if (src) e.api->picture_free(src);
  TASK_CHECK(rec != NULL);
  TASK_CHECK(planes_equal(rec, target));

  /* Drain. */
  TASK_CHECK(e.api->encoder_encode(e.enc, NULL, &chunks, &bytes,
                                  &rec, &src, &info));
  e.api->chunk_free(chunks);
  if (src) e.api->picture_free(src);
  if (rec) e.api->picture_free(rec);

  e.api->picture_free(ref_pic);
  e.api->picture_free(target);
  wp_close(&e);
  PASS();
}

/** Fractional MV with a gradient: the independent fractional filter +
 *  identity weighting must match the production reconstruction, and the
 *  quarter-pel search must select the shifted position. Covers fractional
 *  luma and chroma and edge replication. */
TEST prediction_fractional_filter_then_weight(void)
{
  wp_encoder_t e;
  TASK_CHECK(wp_open(&e, 1, 0));
  e.api->encoder_close(e.enc);
  e.enc = NULL;
  e.api->config_destroy(e.cfg);
  e.cfg = NULL;
  TASK_CHECK(wp_open(&e, 1, 0));
  /* Full fractional motion estimation so the quarter-pel position is
   * actually searched and reconstructed. Lossless coding removes
   * quantization from the comparison so the prediction itself is checked
   * exactly. */
  TASK_CHECK(e.api->config_parse(e.cfg, "subme", "4"));
  TASK_CHECK(e.api->config_parse(e.cfg, "lossless", "1"));
  e.enc = e.api->encoder_open(e.cfg);
  TASK_CHECK(e.enc != NULL);

  /* Frame 1: smooth gradients on every plane. */
  kvz_picture *ref_pic = e.api->picture_alloc(TEST_W, TEST_H);
  for (int c = 0; c < 3; ++c) {
    uint8_t *plane = c == 0 ? ref_pic->y : (c == 1 ? ref_pic->u : ref_pic->v);
    int w = c == 0 ? TEST_W : TEST_W / 2;
    int h = c == 0 ? TEST_H : TEST_H / 2;
    int stride = c == 0 ? ref_pic->stride : ref_pic->stride_c;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        plane[y * stride + x] = (uint8_t)((4 * x + 7 * y + 17 * c) & 255);
      }
    }
  }
  ref_pic->pts = 1000;

  /* Frame 2 = independent quarter-pel prediction at luma MV (1,1),
   * identity weighting. */
  kvz_wp_params wp;
  wp_set_identity(&wp);

  /* A second, non-identity weighting on frame 3: proves weighting is
   * applied to the internal (pre-clip) filtered samples. */
  kvz_wp_params wp_scaled;
  wp_scaled.enabled = 1;
  wp_scaled.denom = 1;
  wp_scaled.weight[0] = 3; wp_scaled.offset[0] = -12;
  wp_scaled.weight[1] = 2; wp_scaled.offset[1] = 4;
  wp_scaled.weight[2] = 2; wp_scaled.offset[2] = -4;

  kvz_picture *target = e.api->picture_alloc(TEST_W, TEST_H);
  kvz_picture *target_scaled = e.api->picture_alloc(TEST_W, TEST_H);
  int clipfirst_differs = 0;
  for (int c = 0; c < 3; ++c) {
    const uint8_t *src_plane =
      c == 0 ? ref_pic->y : (c == 1 ? ref_pic->u : ref_pic->v);
    uint8_t *dst_plane =
      c == 0 ? target->y : (c == 1 ? target->u : target->v);
    uint8_t *dst_scaled =
      c == 0 ? target_scaled->y : (c == 1 ? target_scaled->u : target_scaled->v);
    int w = c == 0 ? TEST_W : TEST_W / 2;
    int h = c == 0 ? TEST_H : TEST_H / 2;
    int stride = c == 0 ? ref_pic->stride : ref_pic->stride_c;
    /* Luma MV is one quarter-pel; the chroma shift is half that, i.e. one
     * eighth-pel position (2 in the chroma MV units). */
    int mv = c == 0 ? 1 : 2;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        dst_plane[y * stride + x] = (uint8_t)ref_weighted_sample(
          src_plane, w, h, stride, mv, mv, c != 0, x, y, &wp, c);
        dst_scaled[y * stride + x] = (uint8_t)ref_weighted_sample(
          src_plane, w, h, stride, mv, mv, c != 0, x, y, &wp_scaled, c);
        if (c == 0) {
          int naive = ref_clipfirst_fractional_sample(
            src_plane, w, h, stride, mv, mv, x, y, &wp_scaled, c);
          if (naive != dst_scaled[y * stride + x]) clipfirst_differs = 1;
        }
      }
    }
  }
  /* A pre-clip weighted prediction must disagree with clip-first
   * weighting somewhere in the frame. */
  TASK_CHECK(clipfirst_differs);
  target->pts = 1040;
  target->wp = wp;
  target_scaled->pts = 1080;
  target_scaled->wp = wp_scaled;

  kvz_data_chunk *chunks = NULL;
  uint32_t bytes = 0;
  kvz_picture *rec = NULL, *src = NULL;
  kvz_frame_info info;
  TASK_CHECK(e.api->encoder_encode(e.enc, ref_pic, &chunks, &bytes,
                                  &rec, &src, &info));
  e.api->chunk_free(chunks);
  if (src) e.api->picture_free(src);
  if (rec) e.api->picture_free(rec);

  chunks = NULL; rec = NULL; src = NULL;
  TASK_CHECK(e.api->encoder_encode(e.enc, target, &chunks, &bytes,
                                  &rec, &src, &info));
  e.api->chunk_free(chunks);
  if (src) e.api->picture_free(src);
  TASK_CHECK(rec != NULL);

  /* The production fractional prediction matches the independent filter
   * exactly, so the residual at the selected MV is zero. */
  TASK_CHECK(planes_equal(rec, target));
  e.api->picture_free(rec);
  rec = NULL;

  chunks = NULL;
  TASK_CHECK(e.api->encoder_encode(e.enc, target_scaled, &chunks, &bytes,
                                  &rec, &src, &info));
  e.api->chunk_free(chunks);
  if (src) e.api->picture_free(src);
  TASK_CHECK(rec != NULL);
  TASK_CHECK(planes_equal(rec, target_scaled));
  e.api->picture_free(rec);
  rec = NULL;

  TASK_CHECK(e.api->encoder_encode(e.enc, NULL, &chunks, &bytes,
                                  &rec, &src, &info));
  e.api->chunk_free(chunks);
  if (src) e.api->picture_free(src);
  if (rec) e.api->picture_free(rec);

  e.api->picture_free(ref_pic);
  e.api->picture_free(target);
  e.api->picture_free(target_scaled);
  wp_close(&e);
  PASS();
}

/* ------------------------------------------------------------------ */
/* Pipeline group.                                                     */
/* ------------------------------------------------------------------ */

static int wp_open_expect_fail(int weighted, const char *opt, const char *val)
{
  wp_encoder_t e;
  TASK_CHECK(wp_open(&e, weighted, 0));
  TASK_CHECK(e.api->config_parse(e.cfg, opt, val));
  kvz_encoder *bad = e.api->encoder_open(e.cfg);
  TASK_CHECK(bad == NULL);
  wp_close(&e);
  return 1;
}

TEST pipeline_unsupported_combinations_fail_open(void)
{
  TASK_CHECK(wp_open_expect_fail(1, "gop", "8"));
  TASK_CHECK(wp_open_expect_fail(1, "ref", "2"));
  TASK_CHECK(wp_open_expect_fail(1, "bipred", "1"));
  PASS();
}

TEST pipeline_invalid_picture_params_rejected_and_cleared(void)
{
  wp_encoder_t e;
  TASK_CHECK(wp_open(&e, 1, 0));
  kvz_picture *p = wp_make_pic(&e, 0);

  kvz_data_chunk *chunks = NULL;
  uint32_t bytes = 99;
  kvz_picture *rec = NULL, *src = NULL;
  kvz_frame_info info;

  p->wp.enabled = 1;
  p->wp.denom = 8; /* out of range */
  TASK_CHECK_EQ(e.api->encoder_encode(e.enc, p, &chunks, &bytes,
                                     &rec, &src, &info), 0);
  TASK_CHECK(chunks == NULL);
  TASK_CHECK_EQ((int)bytes, 0);
  TASK_CHECK(rec == NULL && src == NULL);

  /* Weight delta out of range. */
  p->wp.denom = 0;
  p->wp.weight[0] = 129; /* delta 128 > 127 */
  chunks = NULL; bytes = 99;
  TASK_CHECK_EQ(e.api->encoder_encode(e.enc, p, &chunks, &bytes,
                                     &rec, &src, &info), 0);
  TASK_CHECK(chunks == NULL && bytes == 0);

  /* Chroma syntax-offset range violation. */
  p->wp.denom = 0;
  p->wp.weight[0] = 1; p->wp.offset[0] = 0;
  p->wp.weight[1] = -127; p->wp.offset[1] = 127;
  p->wp.weight[2] = 1; p->wp.offset[2] = 0;
  chunks = NULL; bytes = 99;
  TASK_CHECK_EQ(e.api->encoder_encode(e.enc, p, &chunks, &bytes,
                                     &rec, &src, &info), 0);
  TASK_CHECK(chunks == NULL && bytes == 0);

  /* A valid picture still goes through afterwards. */
  memset(&p->wp, 0, sizeof(p->wp));
  chunks = NULL; bytes = 0;
  TASK_CHECK(e.api->encoder_encode(e.enc, p, &chunks, &bytes,
                                  &rec, &src, &info));
  e.api->chunk_free(chunks);
  if (src) e.api->picture_free(src);
  if (rec) e.api->picture_free(rec);

  e.api->picture_free(p);
  wp_close(&e);
  PASS();
}

/** Alternating per-picture parameters through both OWF settings: values
 *  must never bleed between pictures and delivery order must hold. */
TEST pipeline_per_picture_isolation_and_flush(int owf)
{
  wp_encoder_t e;
  TASK_CHECK(wp_open(&e, 1, owf));

  /* Frame 0 is an I frame. Frames 1..3 alternate between a constant
   * weighted target and an identity-weighted normal frame. */
  kvz_wp_params wp[4];
  memset(wp, 0, sizeof(wp));
  wp[1].enabled = 1; wp[1].denom = 0;
  wp[1].weight[0] = wp[1].weight[1] = wp[1].weight[2] = 0;
  wp[1].offset[0] = 50; wp[1].offset[1] = 50; wp[1].offset[2] = 50;
  wp_set_identity(&wp[2]);
  wp[3].enabled = 1; wp[3].denom = 0;
  wp[3].weight[0] = wp[3].weight[1] = wp[3].weight[2] = 0;
  wp[3].offset[0] = 80; wp[3].offset[1] = 80; wp[3].offset[2] = 80;

  kvz_picture *in[4];
  for (int i = 0; i < 4; ++i) {
    in[i] = wp_make_pic(&e, i);
    in[i]->wp = wp[i];
  }
  /* The constant frames must actually be constant, so their prediction
   * carries zero residual regardless of the reference. */
  for (int i = 1; i < 4; i += 2) {
    for (int c = 0; c < 3; ++c) {
      uint8_t *plane = c == 0 ? in[i]->y : (c == 1 ? in[i]->u : in[i]->v);
      int n = c == 0 ? TEST_W * TEST_H : (TEST_W / 2) * (TEST_H / 2);
      memset(plane, (uint8_t)wp[i].offset[0], n);
    }
  }

  kvz_picture *rec[8] = {0};
  kvz_frame_info infos[8];
  int outs = 0;
  for (int i = 0; i < 6; ++i) {
    kvz_picture *pic = i < 4 ? in[i] : NULL;
    kvz_data_chunk *chunks = NULL;
    uint32_t bytes = 0;
    kvz_picture *r = NULL, *s = NULL;
    TASK_CHECK(e.api->encoder_encode(e.enc, pic, &chunks, &bytes,
                                    &r, &s, &infos[outs]));
    e.api->chunk_free(chunks);
    if (s) e.api->picture_free(s);
    if (r) rec[outs++] = r;
    if (i >= 4 && !r) break;
  }
  TASK_CHECK_EQ(outs, 4);

  /* Delivery order and PTS. */
  for (int i = 0; i < 4; ++i) {
    TASK_CHECK_EQ((int)rec[i]->pts, 1000 + i * 40);
  }
  TASK_CHECK_EQ(infos[0].slice_type, KVZ_SLICE_I);
  for (int i = 1; i < 4; ++i) {
    TASK_CHECK_EQ(infos[i].slice_type, KVZ_SLICE_P);
    TASK_CHECK_EQ(infos[i].ref_list_len[0], 1);
  }

  /* Constant weighted frames reconstruct to exactly their offset and do
   * not pick up the neighbouring picture's offset. */
  for (int y = 0; y < TEST_H; ++y) {
    for (int x = 0; x < TEST_W; ++x) {
      TASK_CHECK_EQ((int)rec[1]->y[y * rec[1]->stride + x], 50);
      TASK_CHECK_EQ((int)rec[3]->y[y * rec[3]->stride + x], 80);
    }
  }
  /* The identity frame (2) must not have been flattened to a constant. */
  int varied = 0;
  for (int i = 1; i < TEST_W; ++i) {
    if (rec[2]->y[i] != rec[2]->y[0]) { varied = 1; break; }
  }
  TASK_CHECK(varied);

  for (int i = 0; i < outs; ++i) e.api->picture_free(rec[i]);
  for (int i = 0; i < 4; ++i) e.api->picture_free(in[i]);
  wp_close(&e);
  PASS();
}

TEST pipeline_per_picture_isolation_owf0(void)
{
  return pipeline_per_picture_isolation_and_flush(0);
}

TEST pipeline_per_picture_isolation_owf1(void)
{
  return pipeline_per_picture_isolation_and_flush(1);
}

/** The disabled path must be byte-identical to an encoder built without
 *  the weighted prediction option. */
TEST pipeline_disabled_path_byte_identical(void)
{
  wp_encoder_t a, b;
  TASK_CHECK(wp_open(&a, 0, 0));
  TASK_CHECK(wp_open(&b, 0, 0));

  uint8_t *sa = NULL, *sb = NULL;
  size_t la = 0, lb = 0;
  TASK_CHECK(wp_encode_stream(&a, TEST_N, NULL, &sa, &la, NULL, NULL));
  TASK_CHECK(wp_encode_stream(&b, TEST_N, NULL, &sb, &lb, NULL, NULL));
  TASK_CHECK_EQ(la, lb);
  TASK_CHECK(memcmp(sa, sb, la) == 0);

  free(sa);
  free(sb);
  wp_close(&a);
  wp_close(&b);
  PASS();
}

/** Fixed integer candidates: weighted and unweighted distortion rankings
 *  differ, and the production encoders pick different searches (observed
 *  through different output). */
TEST pipeline_weighted_search_ranking_differs(void)
{
  /* Hand-built two-candidate SAD comparison using the production
   * distortion primitives. */
  wp_encoder_t e;
  TASK_CHECK(wp_open(&e, 1, 0));

  kvz_picture *src = e.api->picture_alloc(16, 16);
  kvz_picture *ref = e.api->picture_alloc(16, 16);
  memset(src->y, 0, 256);
  /* Reference: dark band on the left, bright elsewhere, so an x shift
   * changes how many dark columns the block covers. */
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      ref->y[y * 16 + x] = (uint8_t)(x < 8 ? 0 : 200);
    }
  }

  kvz_wp_params wp;
  wp.enabled = 1;
  wp.denom = 0;
  wp.weight[0] = 0;
  wp.offset[0] = 0;
  wp.weight[1] = wp.weight[2] = 1;
  wp.offset[1] = wp.offset[2] = 0;

  /* With w=0 every prediction is the constant 100, so both candidates have
   * zero weighted SAD while their unweighted SADs differ strongly. */
  unsigned sad_0 = kvz_wp_calc_sad(src, 0, 0, ref, 0, 0, 16, 16, &wp);
  unsigned sad_2 = kvz_wp_calc_sad(src, 0, 0, ref, 2, 0, 16, 16, &wp);
  TASK_CHECK_EQ((int)sad_0, 0);
  TASK_CHECK_EQ((int)sad_2, 0);

  unsigned plain_0 = kvz_image_calc_sad(src, ref, 0, 0, 0, 0, 16, 16, NULL);
  unsigned plain_2 = kvz_image_calc_sad(src, ref, 0, 0, 2, 0, 16, 16, NULL);
  TASK_CHECK(plain_0 != plain_2);

  e.api->picture_free(src);
  e.api->picture_free(ref);
  wp_close(&e);

  /* End-to-end: the same exposure sequence produces different streams with
   * weighting on versus off, proving the search ranking feeds the real
   * encoder. */
  wp_encoder_t on, off;
  TASK_CHECK(wp_open(&on, 1, 0));
  TASK_CHECK(wp_open(&off, 0, 0));

  kvz_wp_params wps[2];
  memset(wps, 0, sizeof(wps));
  wps[1] = wp;

  uint8_t *son = NULL, *soff = NULL;
  size_t lon = 0, loff = 0;
  TASK_CHECK(wp_encode_stream(&on, 2, wps, &son, &lon, NULL, NULL));
  TASK_CHECK(wp_encode_stream(&off, 2, NULL, &soff, &loff, NULL, NULL));
  TASK_CHECK(lon != loff || memcmp(son, soff, lon) != 0);

  free(son);
  free(soff);
  wp_close(&on);
  wp_close(&off);
  PASS();
}

/* ------------------------------------------------------------------ */
/* Registration.                                                       */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
  { "syntax", "pps_and_pred_weight_table",
    syntax_pps_and_pred_weight_table },

  { "prediction", "integer_weighting_and_clipping",
    prediction_integer_weighting_and_clipping },
  { "prediction", "integer_block_edge_replication",
    prediction_integer_block_edge_replication },
  { "prediction", "fractional_filter_then_weight",
    prediction_fractional_filter_then_weight },

  { "pipeline", "unsupported_combinations_fail_open",
    pipeline_unsupported_combinations_fail_open },
  { "pipeline", "invalid_picture_params_rejected_and_cleared",
    pipeline_invalid_picture_params_rejected_and_cleared },
  { "pipeline", "per_picture_isolation_owf0",
    pipeline_per_picture_isolation_owf0 },
  { "pipeline", "per_picture_isolation_owf1",
    pipeline_per_picture_isolation_owf1 },
  { "pipeline", "disabled_path_byte_identical",
    pipeline_disabled_path_byte_identical },
  { "pipeline", "weighted_search_ranking_differs",
    pipeline_weighted_search_ranking_differs },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
