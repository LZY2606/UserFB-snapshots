#ifndef WEIGHTED_PRED_H_
#define WEIGHTED_PRED_H_
/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided under the 3-clause BSD license
 * distributed with this project.
 ****************************************************************************/

/**
 * \ingroup Reconstruction
 * \file
 * Explicit single-reference weighted prediction for P slices.
 *
 * All prediction samples (integer or fractionally interpolated) are first
 * produced at the encoder's internal sample precision (8-bit samples shifted
 * up by KVZ_WP_INTERNAL_SHIFT bits). The affine weighting is applied at that
 * internal precision and only the final result is clipped to the 8-bit
 * output range, so weighting is never applied to a pre-clipped sample.
 */

#include "global.h" // IWYU pragma: keep

#include "kvazaar.h"

struct encoder_state_t;

/** Internal precision shift for 8-bit weighted prediction (14 - 8 = 6). */
#define KVZ_WP_INTERNAL_SHIFT 6

/** Maximum value of an internal-precision prediction sample. */
#define KVZ_WP_INTERNAL_MAX (PIXEL_MAX << KVZ_WP_INTERNAL_SHIFT)

/**
 * \brief Check the per-picture weighted prediction parameters against the
 *        ranges documented on kvz_wp_params.
 *
 * \return 1 if the parameters are valid (or weighted prediction is
 *         disabled), 0 otherwise.
 */
int kvz_wp_validate_picture(const kvz_wp_params *const wp);

/**
 * \brief Return the weighted prediction parameters effectively active for
 *        the frame represented by the encoder state.
 *
 * The global switch and the I-picture rule (weighting is never applied to
 * the first I picture) are folded into the result. The returned structure
 * is a zero-initialized identity transform when weighting is inactive.
 */
kvz_wp_params kvz_wp_effective(const struct encoder_state_t *const state);

/**
 * \brief Apply the affine weighting to one color plane of internal
 *        precision prediction samples and write the clipped 8-bit result.
 *
 * \param wp        Effective weighted prediction parameters.
 * \param color     COLOR_Y, COLOR_U or COLOR_V.
 * \param internal  Internal precision prediction block (samples are 8-bit
 *                  pixels shifted up by KVZ_WP_INTERNAL_SHIFT).
 * \param i_stride  Stride of the internal block.
 * \param dst       Destination 8-bit block.
 * \param dst_stride Stride of the destination block.
 * \param width     Block width in pixels.
 * \param height    Block height in pixels.
 */
void kvz_wp_apply_internal(const kvz_wp_params *const wp,
                           int color,
                           const int16_t *const internal,
                           const int32_t i_stride,
                           kvz_pixel *const dst,
                           const int32_t dst_stride,
                           const int32_t width,
                           const int32_t height);

/**
 * \brief Apply the affine weighting to an 8-bit prediction block in place.
 *
 * Used for integer-motion-vector predictions whose samples are copied
 * straight from the reference picture. The samples are lifted back to
 * internal precision before weighting, so the result is identical to
 * kvz_wp_apply_internal() fed with pixel << KVZ_WP_INTERNAL_SHIFT.
 */
void kvz_wp_apply_pixels(const kvz_wp_params *const wp,
                         int color,
                         kvz_pixel *const block,
                         const int32_t stride,
                         const int32_t width,
                         const int32_t height);

/**
 * \brief Build an 8-bit weighted prediction block for an integer MV,
 *        extending reference frame borders by edge replication.
 */
void kvz_wp_build_integer_block(const kvz_wp_params *const wp,
                                int color,
                                const kvz_picture *const ref,
                                int32_t ref_x,
                                int32_t ref_y,
                                kvz_pixel *const dst,
                                const int32_t dst_stride,
                                const int32_t width,
                                const int32_t height);

/**
 * \brief Weighted sum of absolute differences for an integer-motion
 *        candidate. This is the production distortion used by the integer
 *        motion search when weighted prediction is enabled.
 *
 * \param src     Source picture.
 * \param pic_x   Top-left of the source block in picture coordinates.
 * \param pic_y   Top-left of the source block in picture coordinates.
 * \param ref     Reference picture.
 * \param ref_x   Top-left of the reference block in picture coordinates
 *                (may point outside the frame).
 * \param ref_y   Top-left of the reference block in picture coordinates
 *                (may point outside the frame).
 * \param width   Block width.
 * \param height  Block height.
 */
unsigned kvz_wp_calc_sad(const kvz_picture *const src,
                         int32_t pic_x,
                         int32_t pic_y,
                         const kvz_picture *const ref,
                         int32_t ref_x,
                         int32_t ref_y,
                         int32_t width,
                         int32_t height,
                         const kvz_wp_params *const wp);

/**
 * \brief Weighted SATD for an integer-motion candidate. Used for the
 *        integer-only fractional search level when weighted prediction is
 *        enabled.
 */
unsigned kvz_wp_calc_satd(const kvz_picture *const src,
                          int32_t pic_x,
                          int32_t pic_y,
                          const kvz_picture *const ref,
                          int32_t ref_x,
                          int32_t ref_y,
                          int32_t width,
                          int32_t height,
                          const kvz_wp_params *const wp);

/* HEVC pred_weight_table syntax derivations. */

/** luma_weight_l0_flag: zero only for the identity luma transform. */
int kvz_wp_luma_weight_flag(const kvz_wp_params *const wp);

/** chroma_weight_l0_flag: shared flag, zero only if both chroma planes
 *  use the identity transform. */
int kvz_wp_chroma_weight_flag(const kvz_wp_params *const wp);

/** delta_luma_weight_l0 = weight[Y] - 2^denom. */
int kvz_wp_delta_luma_weight(const kvz_wp_params *const wp);

/** luma_offset_l0, which is the effective luma offset. */
int kvz_wp_luma_offset(const kvz_wp_params *const wp);

/** delta_chroma_weight_l0 for component c (COLOR_U or COLOR_V). */
int kvz_wp_delta_chroma_weight(const kvz_wp_params *const wp, int color);

/** delta_chroma_offset_l0 for component c (COLOR_U or COLOR_V). */
int kvz_wp_delta_chroma_offset(const kvz_wp_params *const wp, int color);

#endif // WEIGHTED_PRED_H_
