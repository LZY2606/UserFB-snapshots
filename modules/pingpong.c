#include <stdlib.h>
#include <math.h>
#include "soundpipe.h"
#include "h/pingpong.h"

struct sp_pingpong {
    SPFLOAT feedback;
    sp_auxdata buf;      /* two interleaved ring buffers, size frames each */
    uint32_t size;       /* ring length per channel: max_frames + 2 */
    uint32_t max_frames;
    uint32_t pos;        /* write position, shared by both channels */

    double cur;          /* settled delay in frames */

    double fold, fnew;   /* active crossfade endpoints */
    unsigned fade_frames;
    unsigned fade_pos;

    double pend_delay;   /* queued request while a fade is running */
    unsigned pend_fade;
    int pend_valid;
};

static SPFLOAT read_lag(sp_pingpong *p, int channel, double lag)
{
    SPFLOAT *buf = (SPFLOAT *)p->buf.ptr + (size_t)channel * p->size;
    uint32_t back = (uint32_t)lag;
    double f = lag - floor(lag);
    SPFLOAT x = buf[(p->pos + p->size - back) % p->size];
    SPFLOAT y = buf[(p->pos + p->size - back - 1) % p->size];
    return (SPFLOAT)(x * (1.0 - f) + y * f);
}

int sp_pingpong_create(sp_pingpong **p)
{
    *p = malloc(sizeof(sp_pingpong));
    return SP_OK;
}

int sp_pingpong_destroy(sp_pingpong **p)
{
    sp_pingpong *pp = *p;
    sp_auxdata_free(&pp->buf);
    free(*p);
    *p = NULL;
    return SP_OK;
}

int sp_pingpong_init(sp_data *sp, sp_pingpong *p,
        unsigned max_frames, double initial_frames, double feedback)
{
    if (max_frames < 1) return SP_NOT_OK;
    if (initial_frames < 1.0 || initial_frames > max_frames) return SP_NOT_OK;
    if (fabs(feedback) >= 1.0) return SP_NOT_OK;
    p->max_frames = max_frames;
    p->size = max_frames + 2;
    sp_auxdata_alloc(&p->buf, 2 * (size_t)p->size * sizeof(SPFLOAT));
    p->pos = 0;
    p->feedback = (SPFLOAT)feedback;
    p->cur = initial_frames;
    p->fold = p->fnew = initial_frames;
    p->fade_frames = 0;
    p->fade_pos = 0;
    p->pend_valid = 0;
    return SP_OK;
}

int sp_pingpong_change(sp_pingpong *p, double delay_frames, unsigned fade_frames)
{
    if (delay_frames < 1.0 || delay_frames > p->max_frames) return SP_NOT_OK;
    if (p->fade_pos < p->fade_frames) {
        /* a fade is running: keep only the latest valid request */
        p->pend_delay = delay_frames;
        p->pend_fade = fade_frames;
        p->pend_valid = 1;
    } else if (fade_frames == 0) {
        p->cur = delay_frames;
    } else {
        p->fold = p->cur;
        p->fnew = delay_frames;
        p->fade_frames = fade_frames;
        p->fade_pos = 0;
    }
    return SP_OK;
}

int sp_pingpong_compute(sp_data *sp, sp_pingpong *p,
        const SPFLOAT in[2], SPFLOAT out[2])
{
    SPFLOAT *buf = (SPFLOAT *)p->buf.ptr;
    SPFLOAT in0 = in[0], in1 = in[1];
    SPFLOAT wet[2];
    double lag0, lag1, w = 1.0;
    int c;

    if (p->fade_pos < p->fade_frames) {
        p->fade_pos++;
        w = (double)p->fade_pos / p->fade_frames;
        lag0 = p->fold;
        lag1 = p->fnew;
    } else {
        lag0 = lag1 = p->cur;
    }

    for (c = 0; c < 2; c++) {
        wet[c] = (SPFLOAT)((1.0 - w) * read_lag(p, c, lag0) +
                 w * read_lag(p, c, lag1));
    }

    out[0] = wet[0];
    out[1] = wet[1];

    /* one write per channel: own input plus feedback of the other side */
    buf[p->pos] = in0 + p->feedback * wet[1];
    buf[p->size + p->pos] = in1 + p->feedback * wet[0];
    p->pos = (p->pos + 1) % p->size;

    if (p->fade_pos == p->fade_frames && p->fade_frames > 0) {
        /* fade just completed: settle, then adopt any queued request */
        p->cur = p->fnew;
        p->fade_frames = 0;
        p->fade_pos = 0;
        if (p->pend_valid) {
            p->pend_valid = 0;
            if (p->pend_fade == 0) {
                p->cur = p->pend_delay;
            } else {
                p->fold = p->cur;
                p->fnew = p->pend_delay;
                p->fade_frames = p->pend_fade;
                p->fade_pos = 0;
            }
        }
    }
    return SP_OK;
}
