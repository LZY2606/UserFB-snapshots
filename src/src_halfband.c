/*
** Half-band decimate-by-2 kernel for the SRC_HALFBAND_DECIMATE converter.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <string.h>
#include <math.h>

#include "src_halfband.h"

#ifndef M_PI
#define M_PI    3.14159265358979323846
#endif

void
hb_coeffs_init (HBCoeffs *coeffs)
{   double raw [HB_ODD_COUNT] ;
    double sum = 0.0, scale ;
    int k ;

    /*
    ** Ideal half-band kernel sin (pi d / 2) / (pi d) at odd offsets,
    ** tapered by a Blackman window
    **      w (d) = 0.42 + 0.5 cos (pi d / 31) + 0.08 cos (2 pi d / 31)
    ** then scaled so that all odd taps together sum to 0.5.  With the
    ** centre tap fixed at 0.5 the filter has unity DC gain.
    */
    for (k = 0 ; k < HB_ODD_COUNT ; k++)
    {   double d = 2.0 * k + 1.0 ;
        double w = 0.42 + 0.5 * cos (M_PI * d / 31.0) + 0.08 * cos (2.0 * M_PI * d / 31.0) ;
        raw [k] = sin (M_PI * d / 2.0) / (M_PI * d) * w ;
        sum += 2.0 * raw [k] ;              /* both symmetric sides */
        } ;

    scale = 0.5 / sum ;
    for (k = 0 ; k < HB_ODD_COUNT ; k++)
        coeffs->odd [k] = raw [k] * scale ;
    coeffs->center = 0.5 ;

    return ;
} /* hb_coeffs_init */

void
hb_stage_clear (HBStage *stage, int channels)
{
    stage->recv = 0 ;
    stage->prod = 0 ;
    stage->total = 0 ;
    stage->eof = 0 ;
    if (stage->hist)
        memset (stage->hist, 0, sizeof (stage->hist [0]) * channels * HB_STAGE_CAP) ;

    return ;
} /* hb_stage_clear */

uint64_t
hb_stage_buffered (const HBStage *stage)
{   int64_t first ;

    /* Oldest source index still needed : 2 * prod - HB_HALF. */
    first = (stage->prod >= (uint64_t) HB_ODD_COUNT) ?
            (int64_t) (2 * stage->prod) - HB_HALF : 0 ;

    if ((int64_t) stage->recv <= first)
        return 0 ;

    return stage->recv - (uint64_t) first ;
} /* hb_stage_buffered */

int
hb_stage_can_produce (const HBStage *stage)
{
    if (stage->eof)
        return stage->prod < (stage->total + 1) / 2 ;

    /* Need source frame 2 * prod + HB_HALF, ie recv > 2 * prod + HB_HALF. */
    return stage->recv >= 2 * stage->prod + HB_HALF + 1 ;
} /* hb_stage_can_produce */

void
hb_stage_push (HBStage *stage, int channels, const float *frame)
{   uint64_t slot = stage->recv & (HB_STAGE_CAP - 1) ;
    int ch ;

    for (ch = 0 ; ch < channels ; ch++)
        stage->hist [ch * HB_STAGE_CAP + slot] = frame [ch] ;
    stage->recv ++ ;

    return ;
} /* hb_stage_push */

static inline float
hb_stage_at (const HBStage *stage, int channels, int ch, int64_t index)
{
    (void) channels ;

    /* Frames outside the received sequence read as zero.  This covers
    ** both the zero history before source frame 0 and the implicit
    ** zero padding after the final frame once eof is set. */
    if (index < 0 || (uint64_t) index >= stage->recv)
        return 0.0f ;

    return stage->hist [ch * HB_STAGE_CAP + ((uint64_t) index & (HB_STAGE_CAP - 1))] ;
} /* hb_stage_at */

void
hb_stage_produce (HBStage *stage, const HBCoeffs *coeffs, int channels, float *out)
{   int64_t center = 2 * (int64_t) stage->prod ;
    int ch, k ;

    for (ch = 0 ; ch < channels ; ch++)
    {   double acc = coeffs->center * hb_stage_at (stage, channels, ch, center) ;

        /* Structural zeros at even offsets are skipped and symmetric
        ** odd taps are folded together. */
        for (k = 0 ; k < HB_ODD_COUNT ; k++)
        {   int64_t off = 2 * k + 1 ;
            acc += coeffs->odd [k] * (hb_stage_at (stage, channels, ch, center - off)
                    + hb_stage_at (stage, channels, ch, center + off)) ;
            } ;

        out [ch] = (float) acc ;
        } ;

    stage->prod ++ ;

    return ;
} /* hb_stage_produce */
