/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted under the 3-clause BSD license
 * distributed with this project.
 ****************************************************************************/

/**
 * \file
 * Explicit single-reference weighted prediction for P slices.
 *
 * The API expresses the transform at pixel scale with the per-picture
 * denominator d = kvz_wp_params::denom:
 *
 *   pred = Clip(0, 255, ((sample * weight + round(d)) >> d) + offset)
 *
 * where round(d) = 1 << (d - 1) for d > 0 and 0 for d = 0.
 *
 * The encoder's interpolation filters emit samples at internal precision
 * (an 8-bit pixel shifted up by KVZ_WP_INTERNAL_SHIFT bits). The weighting
 * is evaluated at that precision,
 *
 *   ((sample_internal * weight + round(d) * 2^6) >> (6 + d)) + offset
 *
 * which is algebraically identical to the pixel-scale formula but keeps
 * the weight multiplication ahead of every clipping stage. The only clip
 * to 0..255 happens on the final weighted value.
 */

#include "weighted_pred.h"

#include <stdlib.h>
#include <string.h>

#include "encoderstate.h"
#include "image.h"
#include "strategies/strategies-picture.h"

/** Floor division of a by b where b is positive. */
static INLINE int32_t wp_floor_div(const int32_t a, const int32_t b)
{
  return (a >= 0) ? (a / b) : -((-a + b - 1) / b);
}

int kvz_wp_validate_picture(const kvz_wp_params *const wp)
{
  if (wp == NULL || !wp->enabled) {
    return 1;
  }

  if (wp->denom < 0 || wp->denom > 7) {
    return 0;
  }

  const int base = 1 << wp->denom;

  for (int c = 0; c < 3; ++c) {
    const int delta_weight = wp->weight[c] - base;
    if (delta_weight < -128 || delta_weight > 127) {
      return 0;
    }
    if (wp->offset[c] < -128 || wp->offset[c] > 128) {
      return 0;
    }
  }

  // Chroma-only range on the syntax delta_chroma_offset:
  // -512 <= offset - 128 + floor(128 * weight / 2^denom) <= 511.
  for (int c = COLOR_U; c <= COLOR_V; ++c) {
    const int scaled = wp_floor_div(128 * wp->weight[c], base);
    const int syntax_offset = wp->offset[c] - 128 + scaled;
    if (syntax_offset < -512 || syntax_offset > 511) {
      return 0;
    }
  }

  return 1;
}

kvz_wp_params kvz_wp_effective(const struct encoder_state_t *const state)
{
  kvz_wp_params identity;
  memset(&identity, 0, sizeof(identity));

  if (!state->encoder_control->cfg.weighted_pred) {
    return identity;
  }

  // Weighting is signalled and applied on P pictures only. The first I
  // picture never carries a pred_weight_table.
  if (state->frame->slicetype == KVZ_SLICE_I || state->frame->is_irap) {
    return identity;
  }

  const kvz_picture *const source = state->tile->frame->source;
  if (source == NULL || !source->wp.enabled) {
    return identity;
  }

  return source->wp;
}

static INLINE int32_t wp_rounding_internal(const kvz_wp_params *const wp)
{
  const int32_t round_pixel = wp->denom ? (1 << (wp->denom - 1)) : 0;
  return round_pixel << KVZ_WP_INTERNAL_SHIFT;
}

static INLINE kvz_pixel wp_weight_sample(const kvz_wp_params *const wp,
                                         const int color,
                                         const int32_t internal_sample)
{
  const int64_t scaled = (int64_t)internal_sample * wp->weight[color];
  const int32_t rounded =
    (int32_t)((scaled + wp_rounding_internal(wp))
              >> (KVZ_WP_INTERNAL_SHIFT + wp->denom));
  return (kvz_pixel)CLIP(0, PIXEL_MAX, rounded + wp->offset[color]);
}

void kvz_wp_apply_internal(const kvz_wp_params *const wp,
                           int color,
                           const int16_t *const internal,
                           const int32_t i_stride,
                           kvz_pixel *const dst,
                           const int32_t dst_stride,
                           const int32_t width,
                           const int32_t height)
{
  for (int32_t y = 0; y < height; ++y) {
    const int16_t *src_row = internal + y * i_stride;
    kvz_pixel *dst_row = dst + y * dst_stride;
    for (int32_t x = 0; x < width; ++x) {
      dst_row[x] = wp_weight_sample(wp, color, src_row[x]);
    }
  }
}

void kvz_wp_apply_pixels(const kvz_wp_params *const wp,
                         int color,
                         kvz_pixel *const block,
                         const int32_t stride,
                         const int32_t width,
                         const int32_t height)
{
  for (int32_t y = 0; y < height; ++y) {
    kvz_pixel *row = block + y * stride;
    for (int32_t x = 0; x < width; ++x) {
      row[x] = wp_weight_sample(wp, color,
                                (int32_t)row[x] << KVZ_WP_INTERNAL_SHIFT);
    }
  }
}

static const kvz_pixel *wp_component_plane(const kvz_picture *const pic,
                                           const int color)
{
  if (color == COLOR_Y) return pic->y;
  if (color == COLOR_U) return pic->u;
  return pic->v;
}

void kvz_wp_build_integer_block(const kvz_wp_params *const wp,
                                int color,
                                const kvz_picture *const ref,
                                int32_t ref_x,
                                int32_t ref_y,
                                kvz_pixel *const dst,
                                const int32_t dst_stride,
                                const int32_t width,
                                const int32_t height)
{
  const int32_t plane_w = color == COLOR_Y ? ref->width : ref->width_c;
  const int32_t plane_h = color == COLOR_Y ? ref->height : ref->height_c;
  const int32_t plane_stride = color == COLOR_Y ? ref->stride : ref->stride_c;
  const kvz_pixel *const plane = wp_component_plane(ref, color);

  for (int32_t y = 0; y < height; ++y) {
    const int32_t cy = CLIP(0, plane_h - 1, ref_y + y);
    kvz_pixel *dst_row = dst + y * dst_stride;
    for (int32_t x = 0; x < width; ++x) {
      const int32_t cx = CLIP(0, plane_w - 1, ref_x + x);
      dst_row[x] = wp_weight_sample(wp, color,
                                    (int32_t)plane[cy * plane_stride + cx]
                                      << KVZ_WP_INTERNAL_SHIFT);
    }
  }
}

unsigned kvz_wp_calc_sad(const kvz_picture *const src,
                         int32_t pic_x,
                         int32_t pic_y,
                         const kvz_picture *const ref,
                         int32_t ref_x,
                         int32_t ref_y,
                         int32_t width,
                         int32_t height,
                         const kvz_wp_params *const wp)
{
  // Luma distortion drives the integer motion search, matching the
  // unweighted path which is luma-only at this stage.
  const kvz_pixel *src_plane = src->y;
  const kvz_pixel *ref_plane = ref->y;
  const int32_t src_stride = src->stride;
  const int32_t ref_stride = ref->stride;
  const int32_t ref_w = ref->width;
  const int32_t ref_h = ref->height;

  uint32_t sad = 0;
  for (int32_t y = 0; y < height; ++y) {
    const int32_t ry = CLIP(0, ref_h - 1, ref_y + y);
    const kvz_pixel *src_row = src_plane + (pic_y + y) * src_stride + pic_x;
    for (int32_t x = 0; x < width; ++x) {
      const int32_t rx = CLIP(0, ref_w - 1, ref_x + x);
      const kvz_pixel pred =
        wp_weight_sample(wp, COLOR_Y,
                         (int32_t)ref_plane[ry * ref_stride + rx]
                           << KVZ_WP_INTERNAL_SHIFT);
      sad += (uint32_t)abs((int)src_row[x] - (int)pred);
    }
  }
  return sad;
}

unsigned kvz_wp_calc_satd(const kvz_picture *const src,
                          int32_t pic_x,
                          int32_t pic_y,
                          const kvz_picture *const ref,
                          int32_t ref_x,
                          int32_t ref_y,
                          int32_t width,
                          int32_t height,
                          const kvz_wp_params *const wp)
{
  ALIGNED(64) kvz_pixel pred_block[LCU_LUMA_SIZE];
  kvz_wp_build_integer_block(wp, COLOR_Y, ref, ref_x, ref_y,
                             pred_block, width, width, height);

  const kvz_pixel *src_block =
    src->y + pic_y * src->stride + pic_x;
  return kvz_satd_any_size(width, height,
                           pred_block, width,
                           src_block, src->stride);
}

int kvz_wp_luma_weight_flag(const kvz_wp_params *const wp)
{
  const int base = 1 << wp->denom;
  return !(wp->weight[COLOR_Y] == base && wp->offset[COLOR_Y] == 0);
}

int kvz_wp_chroma_weight_flag(const kvz_wp_params *const wp)
{
  const int base = 1 << wp->denom;
  for (int c = COLOR_U; c <= COLOR_V; ++c) {
    if (wp->weight[c] != base || wp->offset[c] != 0) {
      return 1;
    }
  }
  return 0;
}

int kvz_wp_delta_luma_weight(const kvz_wp_params *const wp)
{
  return wp->weight[COLOR_Y] - (1 << wp->denom);
}

int kvz_wp_luma_offset(const kvz_wp_params *const wp)
{
  return wp->offset[COLOR_Y];
}

int kvz_wp_delta_chroma_weight(const kvz_wp_params *const wp, int color)
{
  return wp->weight[color] - (1 << wp->denom);
}

int kvz_wp_delta_chroma_offset(const kvz_wp_params *const wp, int color)
{
  const int base = 1 << wp->denom;
  // floor(128 * weight / 2^denom); weights can be negative when denom is 0.
  const int scaled = wp_floor_div(128 * wp->weight[color], base);
  return wp->offset[color] - 128 + scaled;
}
