#include <stdlib.h>
#include <math.h>
#include "soundpipe.h"
#include "h/pingpong.h"

/* Stereo ping-pong delay.
 *
 * Two ring buffers share one write position: every compute() call reads
 * each channel's delayed wet signal first, then writes each history slot
 * exactly once (own input + feedback * opposite wet signal).  Delay-time
 * changes crossfade two fractional taps read from the same history, so the
 * tail is never cleared or rewritten. */

struct sp_pingpong {
    unsigned max_frames;
    unsigned pos;
    SPFLOAT feedback;
    SPFLOAT delay;          /* active delay length, in frames */

    sp_auxdata buf[2];      /* per-channel history */

    int fading;             /* a crossfade is in progress */
    SPFLOAT old_delay;
    SPFLOAT new_delay;
    unsigned fade_len;      /* total frames of the crossfade */
    unsigned fade_left;     /* frames remaining, current one included */

    int queued;             /* a legal change arrived mid-fade */
    SPFLOAT queued_delay;
    unsigned queued_fade;
};

int sp_pingpong_create(sp_pingpong **p)
{
    if (p == NULL) return SP_NOT_OK;
    *p = malloc(sizeof(sp_pingpong));
    if (*p == NULL) return SP_NOT_OK;
    return SP_OK;
}

int sp_pingpong_destroy(sp_pingpong **p)
{
    sp_pingpong *pp;
    if (p == NULL || *p == NULL) return SP_NOT_OK;
    pp = *p;
    sp_auxdata_free(&pp->buf[0]);
    sp_auxdata_free(&pp->buf[1]);
    free(pp);
    *p = NULL;
    return SP_OK;
}

int sp_pingpong_init(sp_data *sp, sp_pingpong *p,
        unsigned max_frames, double initial_frames, double feedback)
{
    (void)sp;
    if (p == NULL || max_frames == 0) return SP_NOT_OK;
    if (!isfinite(initial_frames) ||
            initial_frames < 1.0 || initial_frames > (double)max_frames)
        return SP_NOT_OK;
    if (!isfinite(feedback) || fabs(feedback) >= 1.0) return SP_NOT_OK;

    p->max_frames = max_frames;
    p->pos = 0;
    p->feedback = (SPFLOAT)feedback;
    p->delay = (SPFLOAT)initial_frames;

    sp_auxdata_alloc(&p->buf[0], max_frames * sizeof(SPFLOAT));
    sp_auxdata_alloc(&p->buf[1], max_frames * sizeof(SPFLOAT));
    if (p->buf[0].ptr == NULL || p->buf[1].ptr == NULL) {
        sp_auxdata_free(&p->buf[0]);
        sp_auxdata_free(&p->buf[1]);
        return SP_NOT_OK;
    }

    p->fading = 0;
    p->queued = 0;
    return SP_OK;
}

int sp_pingpong_change(sp_pingpong *p,
        double delay_frames, unsigned fade_frames)
{
    if (p == NULL || !isfinite(delay_frames) ||
            delay_frames < 1.0 || delay_frames > (double)p->max_frames)
        return SP_NOT_OK;

    /* While a crossfade is running only the last legal request is kept;
     * it cuts in on the frame after the current transition finishes. */
    if (p->fading) {
        p->queued = 1;
        p->queued_delay = (SPFLOAT)delay_frames;
        p->queued_fade = fade_frames;
        return SP_OK;
    }

    if (fade_frames == 0) {
        p->delay = (SPFLOAT)delay_frames;
    } else {
        p->fading = 1;
        p->old_delay = p->delay;
        p->new_delay = (SPFLOAT)delay_frames;
        p->fade_len = fade_frames;
        p->fade_left = fade_frames;
    }
    return SP_OK;
}

/* Fractional read of one history buffer, linearly interpolated between the
 * two samples adjacent to the requested delay. */
static SPFLOAT read_delay(const SPFLOAT *buf, unsigned max_frames,
        unsigned pos, SPFLOAT delay)
{
    unsigned whole = (unsigned)floor((double)delay);
    SPFLOAT frac = delay - (SPFLOAT)whole;
    unsigned idx = (pos + max_frames - whole) % max_frames;
    unsigned prev = (idx + max_frames - 1) % max_frames;
    return buf[idx] * (1.0f - frac) + buf[prev] * frac;
}

int sp_pingpong_compute(sp_data *sp, sp_pingpong *p,
        const SPFLOAT in[2], SPFLOAT out[2])
{
    SPFLOAT in0, in1, wet0, wet1;
    SPFLOAT *buf0, *buf1;
    (void)sp;
    if (p == NULL || in == NULL || out == NULL) return SP_NOT_OK;

    /* A queued request starts on the first frame after the prior fade. */
    if (!p->fading && p->queued) {
        p->queued = 0;
        if (p->queued_fade == 0) {
            p->delay = p->queued_delay;
        } else {
            p->fading = 1;
            p->old_delay = p->delay;
            p->new_delay = p->queued_delay;
            p->fade_len = p->queued_fade;
            p->fade_left = p->queued_fade;
        }
    }

    in0 = in[0];
    in1 = in[1];
    buf0 = (SPFLOAT *)p->buf[0].ptr;
    buf1 = (SPFLOAT *)p->buf[1].ptr;

    if (p->fading) {
        SPFLOAT w_new = (SPFLOAT)(p->fade_len - p->fade_left + 1) /
                        (SPFLOAT)p->fade_len;
        SPFLOAT w_old = 1.0f - w_new;
        wet0 = read_delay(buf0, p->max_frames, p->pos, p->old_delay) * w_old +
               read_delay(buf0, p->max_frames, p->pos, p->new_delay) * w_new;
        wet1 = read_delay(buf1, p->max_frames, p->pos, p->old_delay) * w_old +
               read_delay(buf1, p->max_frames, p->pos, p->new_delay) * w_new;

        --p->fade_left;
        if (p->fade_left == 0) {
            p->fading = 0;
            p->delay = p->new_delay;
        }
    } else {
        wet0 = read_delay(buf0, p->max_frames, p->pos, p->delay);
        wet1 = read_delay(buf1, p->max_frames, p->pos, p->delay);
    }

    /* One write per channel per call, after both wet taps are computed. */
    buf0[p->pos] = in0 + p->feedback * wet1;
    buf1[p->pos] = in1 + p->feedback * wet0;
    p->pos = (p->pos + 1) % p->max_frames;

    out[0] = wet0;
    out[1] = wet1;
    return SP_OK;
}
