/*
 *  abr_feedback.c -- ABR closed-loop feedback implementation
 *
 *  Copyright (c) 2026 LAME project
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 */

#ifdef HAVE_CONFIG_H
# include <config.h>
#endif

#include <stdint.h>

#include "lame.h"
#include "machine.h"
#include "encoder.h"
#include "util.h"
#include "bitstream.h"
#include "lame_global_flags.h"

#include "abr_feedback.h"

/*
 * The signed ledger error is spread over this many frame budgets.  It is
 * a response window, not a sliding average: every frame keeps steering the
 * quantization budget, so the accumulated error is actually used by the
 * encoder instead of being reported only.  32 frames is well under one
 * second, so a target change converges within a few hundred frames, while
 * the multiplier clamp below keeps the correction from fighting the
 * psychoacoustic/bit-reservoir dynamics.
 */
#define ABR_FEEDBACK_WINDOW     32

/* keep the correction away from pathological multipliers */
#define ABR_FEEDBACK_FACTOR_MIN 0.5
#define ABR_FEEDBACK_FACTOR_MAX 1.5


void
abr_feedback_init(lame_internal_flags * gfc)
{
    AbrFeedback_t *const fb = &gfc->abr_feedback;
    SessionConfig_t const *const cfg = &gfc->cfg;

    fb->enabled = 1;
    fb->ended = 0;
    fb->target_kbps = cfg->vbr_avg_bitrate_kbps;
    fb->min_kbps = bitrate_table[cfg->version][cfg->vbr_min_bitrate_index];
    fb->max_kbps = bitrate_table[cfg->version][cfg->vbr_max_bitrate_index];
    fb->frames = 0;
    fb->encoded_bits = 0;
    fb->budget_bit_samples = 0;
}


void
abr_feedback_frame_end(lame_internal_flags * gfc)
{
    AbrFeedback_t *const fb = &gfc->abr_feedback;
    SessionConfig_t const *const cfg = &gfc->cfg;
    int const framesize = 576 * cfg->mode_gr;

    if (!fb->enabled)
        return;

    /*
     * getframebits() is the physical on-wire size of this very frame
     * (header, CRC, side info, main data and padding), independent of
     * how copy_buffer() chooses to deliver it.  Tag frames never reach
     * lame_encode_mp3_frame(), so ID3/Xing data cannot be booked here.
     */
    fb->encoded_bits += (uint64_t) getframebits(gfc);
    fb->budget_bit_samples +=
        (uint64_t) fb->target_kbps * 1000u * (unsigned) framesize;
    fb->frames += 1;
}


FLOAT
abr_feedback_budget_factor(lame_internal_flags const * gfc)
{
    AbrFeedback_t const *const fb = &gfc->abr_feedback;
    SessionConfig_t const *const cfg = &gfc->cfg;
    int const framesize = 576 * cfg->mode_gr;
    double  mean_frame_bits;
    double  budget_bits;
    double  error_bits;
    double  factor;

    if (!fb->enabled || fb->frames == 0)
        return (FLOAT) 1.0;

    mean_frame_bits =
        (double) fb->target_kbps * 1000.0 * framesize / cfg->samplerate_out;

    /* exact accumulated budget: divide the sample counter only here,
       never per frame, so no per-frame truncation is introduced */
    budget_bits = (double) fb->budget_bit_samples / cfg->samplerate_out;

    /* signed error, positive means the stream overspent its budget */
    error_bits = (double) fb->encoded_bits - budget_bits;

    factor = 1.0 - error_bits / (ABR_FEEDBACK_WINDOW * mean_frame_bits);

    if (factor < ABR_FEEDBACK_FACTOR_MIN)
        factor = ABR_FEEDBACK_FACTOR_MIN;
    if (factor > ABR_FEEDBACK_FACTOR_MAX)
        factor = ABR_FEEDBACK_FACTOR_MAX;

    return (FLOAT) factor;
}


void
abr_feedback_mark_ended(lame_internal_flags * gfc)
{
    if (gfc->abr_feedback.enabled)
        gfc->abr_feedback.ended = 1;
}


/*=====================================================================*
 *  public API
 *=====================================================================*/

int CDECL
lame_set_abr_feedback(lame_global_flags * gfp, int enable)
{
    lame_internal_flags *gfc;

    if (!is_lame_global_flags_valid(gfp))
        return -1;
    if (enable != 0 && enable != 1)
        return -1;

    gfc = gfp->internal_flags;
    /* reject once lame_init_params() has succeeded; the internal flags
       exist right after lame_init() but are not "valid" until then */
    if (gfc != 0 && is_lame_internal_flags_valid(gfc))
        return -1;

    gfp->abr_feedback = enable;
    return 0;
}


int CDECL
lame_set_abr_target(lame_t gfp, int kbps)
{
    lame_internal_flags *gfc;
    AbrFeedback_t *fb;

    if (!is_lame_global_flags_valid(gfp))
        return -1;

    gfc = gfp->internal_flags;
    if (!is_lame_internal_flags_valid(gfc))
        return -1;

    fb = &gfc->abr_feedback;
    if (!fb->enabled || fb->ended)
        return -1;
    if (kbps < fb->min_kbps || kbps > fb->max_kbps)
        return -1;

    /* takes effect at the next encoded frame; repeated calls before
       that frame simply overwrite the pending value */
    fb->target_kbps = kbps;
    return 0;
}


int CDECL
lame_get_abr_feedback_stats(lame_t gfp, lame_abr_feedback_stats * stats)
{
    lame_internal_flags const *gfc;
    AbrFeedback_t const *fb;

    if (stats == 0)
        return -1;
    if (!is_lame_global_flags_valid(gfp))
        return -1;

    gfc = gfp->internal_flags;
    if (!is_lame_internal_flags_valid(gfc))
        return -1;

    fb = &gfc->abr_feedback;
    if (!fb->enabled)
        return -1;

    stats->frames = fb->frames;
    stats->encoded_bits = fb->encoded_bits;
    stats->budget_bit_samples = fb->budget_bit_samples;
    stats->target_kbps = fb->target_kbps;
    return 0;
}
