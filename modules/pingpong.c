#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "soundpipe.h"
#include "h/pingpong.h"

struct sp_pingpong {
    uint32_t max_frames;
    uint32_t bufsize;
    sp_auxdata buf[2];
    uint32_t pos;
    SPFLOAT feedback;
    double delay;
    double target;
    int active;
    uint32_t fade_total;
    uint32_t fade_frame;
    int pending;
    double pending_delay;
    uint32_t pending_fade;
    int ready;
};

int sp_pingpong_create(sp_pingpong **p)
{
    if (p == NULL) return SP_NOT_OK;
    *p = malloc(sizeof(sp_pingpong));
    if (*p == NULL) return SP_NOT_OK;
    memset(*p, 0, sizeof(sp_pingpong));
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

int sp_pingpong_init(sp_data *sp, sp_pingpong *p, unsigned max_frames,
        double initial_frames, double feedback)
{
    uint32_t bufsize;

    (void)sp;
    if (p == NULL) return SP_NOT_OK;
    if (max_frames < 1) return SP_NOT_OK;
    if (!(initial_frames >= 1.0)) return SP_NOT_OK;
    if (!(initial_frames <= (double)max_frames)) return SP_NOT_OK;
    if (!(feedback > -1.0 && feedback < 1.0)) return SP_NOT_OK;

    if (p->ready) {
        p->ready = 0;
        sp_auxdata_free(&p->buf[0]);
        sp_auxdata_free(&p->buf[1]);
    }

    bufsize = (uint32_t)max_frames + 1;
    p->max_frames = (uint32_t)max_frames;
    p->bufsize = bufsize;
    sp_auxdata_alloc(&p->buf[0], (size_t)bufsize * sizeof(SPFLOAT));
    sp_auxdata_alloc(&p->buf[1], (size_t)bufsize * sizeof(SPFLOAT));
    if (p->buf[0].ptr == NULL || p->buf[1].ptr == NULL) {
        sp_auxdata_free(&p->buf[0]);
        sp_auxdata_free(&p->buf[1]);
        p->buf[0].ptr = NULL;
        p->buf[0].size = 0;
        p->buf[1].ptr = NULL;
        p->buf[1].size = 0;
        return SP_NOT_OK;
    }
    p->pos = 0;
    p->feedback = (SPFLOAT)feedback;
    p->delay = initial_frames;
    p->target = initial_frames;
    p->active = 0;
    p->fade_total = 0;
    p->fade_frame = 0;
    p->pending = 0;
    p->pending_delay = initial_frames;
    p->pending_fade = 0;
    p->ready = 1;
    return SP_OK;
}

int sp_pingpong_change(sp_pingpong *p, double delay_frames,
        unsigned fade_frames)
{
    if (p == NULL || !p->ready) return SP_NOT_OK;
    if (!(delay_frames >= 1.0)) return SP_NOT_OK;
    if (!(delay_frames <= (double)p->max_frames)) return SP_NOT_OK;

    if (p->active) {
        /* only the last legal request during a transition survives */
        p->pending = 1;
        p->pending_delay = delay_frames;
        p->pending_fade = fade_frames;
    } else {
        p->target = delay_frames;
        p->fade_total = fade_frames;
        p->fade_frame = 0;
        p->active = 1;
        p->pending = 0;
    }
    return SP_OK;
}

/* Read the delay line at a fractional number of frames in the past.
 * Interpolates linearly between the two neighbouring samples. */
static double read_tap(const SPFLOAT *buf, uint32_t bufsize, uint32_t pos,
        double frames)
{
    double kf = floor(frames);
    double frac = frames - kf;
    uint32_t k = (uint32_t)kf % bufsize;
    uint32_t i0 = (pos + bufsize - k) % bufsize;
    double x0;
    double x1;
    uint32_t i1;

    if (frac == 0.0) return (double)buf[i0];
    i1 = (i0 + bufsize - 1) % bufsize;
    x0 = (double)buf[i0];
    x1 = (double)buf[i1];
    return x0 * (1.0 - frac) + x1 * frac;
}

int sp_pingpong_compute(sp_data *sp, sp_pingpong *p, const SPFLOAT in[2],
        SPFLOAT out[2])
{
    SPFLOAT input[2];
    double wet[2];
    int ch;

    (void)sp;
    if (p == NULL || !p->ready || in == NULL || out == NULL) return SP_NOT_OK;

    /* in and out may be the same array */
    input[0] = in[0];
    input[1] = in[1];

    if (p->active) {
        double w = 1.0;
        double old_delay = p->delay;
        double new_delay = p->target;

        p->fade_frame++;
        if (p->fade_total > 0) {
            w = (double)p->fade_frame / (double)p->fade_total;
            if (w > 1.0) w = 1.0;
        }

        for (ch = 0; ch < 2; ch++) {
            double a = read_tap((SPFLOAT *)p->buf[ch].ptr, p->bufsize,
                    p->pos, old_delay);
            double b = read_tap((SPFLOAT *)p->buf[ch].ptr, p->bufsize,
                    p->pos, new_delay);
            wet[ch] = a * (1.0 - w) + b * w;
        }

        if (p->fade_total == 0 || p->fade_frame >= p->fade_total) {
            p->delay = p->target;
            p->active = 0;
            if (p->pending) {
                /* switch to the queued request on the following frame */
                p->target = p->pending_delay;
                p->fade_total = p->pending_fade;
                p->fade_frame = 0;
                p->active = 1;
                p->pending = 0;
            }
        }
    } else {
        for (ch = 0; ch < 2; ch++) {
            wet[ch] = read_tap((SPFLOAT *)p->buf[ch].ptr, p->bufsize,
                    p->pos, p->delay);
        }
    }

    out[0] = (SPFLOAT)wet[0];
    out[1] = (SPFLOAT)wet[1];

    /* exactly one history write per channel: this input plus feedback
     * times the opposite channel's wet output for this frame. */
    ((SPFLOAT *)p->buf[0].ptr)[p->pos] =
        input[0] + p->feedback * (SPFLOAT)wet[1];
    ((SPFLOAT *)p->buf[1].ptr)[p->pos] =
        input[1] + p->feedback * (SPFLOAT)wet[0];

    p->pos = (p->pos + 1) % p->bufsize;
    return SP_OK;
}
