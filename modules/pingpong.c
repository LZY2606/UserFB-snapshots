#include <stdlib.h>
#include <math.h>
#include "soundpipe.h"
#include "../h/pingpong.h"

/*
 * Stereo ping-pong delay.
 *
 * Each channel owns a circular history of its own past samples; the wet
 * output of channel c is a (possibly linearly interpolated) read of that
 * channel's history at the current delay. Feedback is cross-coupled: the
 * sample written into channel c's history is the channel's own input plus
 * the fixed feedback gain times the opposite channel's wet output for the
 * same frame.
 *
 * Delay automation is a small state machine. A change with fade_frames N>0
 * arms a crossfade whose frame j (1 <= j <= N) mixes the old delay with
 * weight 1 - j/N and the new delay with weight j/N; both taps read the same
 * history. A change arriving while a fade is running only replaces the
 * parked request, which is activated on the frame after the running fade
 * finishes.
 */

struct sp_pingpong {
    double *mem;                /* single allocation holding both rings */
    double *hist[2];            /* hist[0] = left, hist[1] = right */
    size_t cap;                 /* ring slots, max_frames + 1 */
    unsigned max_frames;
    double feedback;            /* fixed, |feedback| < 1 */

    unsigned long long frames;  /* computes already processed (= frame index) */
    double delay;               /* settled delay in frames */

    int fading;                 /* a crossfade is active */
    double old_delay;
    double new_delay;
    unsigned fade_total;        /* N */
    unsigned fade_done;         /* fade frames already consumed */

    int pending;                /* a legal request is parked mid-fade */
    double pending_delay;
    unsigned pending_fade;
};

int sp_pingpong_create(sp_pingpong **pp)
{
    sp_pingpong *p;
    if (pp == NULL) {
        return SP_NOT_OK;
    }
    p = (sp_pingpong *)calloc(1, sizeof(*p));
    if (p == NULL) {
        return SP_NOT_OK;
    }
    *pp = p;
    return SP_OK;
}

int sp_pingpong_destroy(sp_pingpong **pp)
{
    sp_pingpong *p;
    if (pp == NULL || *pp == NULL) {
        return SP_NOT_OK;
    }
    p = *pp;
    free(p->mem);
    free(p);
    *pp = NULL;
    return SP_OK;
}

static int pingpong_valid_delay(const sp_pingpong *p, double d)
{
    return isfinite(d) && d >= 1.0 && d <= (double)p->max_frames;
}

int sp_pingpong_init(sp_data *sp, sp_pingpong *p,
        unsigned max_frames, double initial_frames, double feedback)
{
    size_t cap;
    double *mem;

    (void)sp; /* delay is specified in frames, so the sample rate is unused */

    if (p == NULL) {
        return SP_NOT_OK;
    }
    if (max_frames == 0) {
        return SP_NOT_OK;
    }
    if (!(initial_frames >= 1.0 && initial_frames <= (double)max_frames)) {
        return SP_NOT_OK;
    }
    if (!(feedback > -1.0 && feedback < 1.0)) {
        return SP_NOT_OK;
    }

    /* One extra slot keeps the interpolation's far neighbor non-aliased. */
    cap = (size_t)max_frames + 1;
    mem = (double *)calloc(2 * cap, sizeof(double));
    if (mem == NULL) {
        return SP_NOT_OK;
    }

    free(p->mem);
    p->mem = mem;
    p->hist[0] = mem;
    p->hist[1] = mem + cap;
    p->cap = cap;
    p->max_frames = max_frames;
    p->feedback = feedback;

    p->frames = 0;
    p->delay = initial_frames;

    p->fading = 0;
    p->old_delay = initial_frames;
    p->new_delay = initial_frames;
    p->fade_total = 0;
    p->fade_done = 0;

    p->pending = 0;
    p->pending_delay = initial_frames;
    p->pending_fade = 0;

    return SP_OK;
}

int sp_pingpong_change(sp_pingpong *p, double delay_frames,
        unsigned fade_frames)
{
    if (p == NULL) {
        return SP_NOT_OK;
    }
    /* Illegal requests must not disturb any running or queued transition. */
    if (!pingpong_valid_delay(p, delay_frames)) {
        return SP_NOT_OK;
    }

    if (p->fading) {
        /* Last legal request wins; it starts after the current fade. */
        p->pending = 1;
        p->pending_delay = delay_frames;
        p->pending_fade = fade_frames;
    } else if (fade_frames == 0) {
        p->delay = delay_frames;
    } else {
        p->fading = 1;
        p->old_delay = p->delay;
        p->new_delay = delay_frames;
        p->fade_total = fade_frames;
        p->fade_done = 0;
    }
    return SP_OK;
}

/*
 * Read the history sample `age` frames before the current frame. Frames
 * before the start of time are silence, matching an infinite zero-padded
 * history.
 */
static double pingpong_hist_read(const sp_pingpong *p, int channel,
        unsigned long long age)
{
    unsigned long long frame = p->frames;
    if (age > frame) {
        return 0.0;
    }
    return p->hist[channel][(size_t)((frame - age) % p->cap)];
}

/*
 * Linear interpolation at a fractional delay d = k + f:
 *   (1 - f) * h[i-k] + f * h[i-k-1].
 */
static double pingpong_read_delay(const sp_pingpong *p, int channel,
        double delay_frames)
{
    double whole = floor(delay_frames);
    unsigned long long k = (unsigned long long)whole;
    double frac = delay_frames - whole;
    double near_smp = pingpong_hist_read(p, channel, k);
    double far_smp = pingpong_hist_read(p, channel, k + 1);
    return near_smp * (1.0 - frac) + far_smp * frac;
}

int sp_pingpong_compute(sp_data *sp, sp_pingpong *p,
        const SPFLOAT in[2], SPFLOAT out[2])
{
    double wet[2];
    double in0, in1;
    double feedback;
    size_t slot;

    (void)sp;

    if (p == NULL || in == NULL || out == NULL || p->mem == NULL) {
        return SP_NOT_OK;
    }

    /* A request parked during the previous fade switches in on this frame. */
    if (!p->fading && p->pending) {
        p->old_delay = p->delay;
        p->new_delay = p->pending_delay;
        p->fade_total = p->pending_fade;
        p->fade_done = 0;
        p->fading = (p->pending_fade > 0);
        if (p->pending_fade == 0) {
            p->delay = p->pending_delay;
        }
        p->pending = 0;
    }

    if (p->fading) {
        double weight_new;
        double weight_old;

        p->fade_done++;
        weight_new = (double)p->fade_done / (double)p->fade_total;
        weight_old = 1.0 - weight_new;

        /* Old and new taps read the very same pair of channel histories. */
        wet[0] = pingpong_read_delay(p, 0, p->old_delay) * weight_old
               + pingpong_read_delay(p, 0, p->new_delay) * weight_new;
        wet[1] = pingpong_read_delay(p, 1, p->old_delay) * weight_old
               + pingpong_read_delay(p, 1, p->new_delay) * weight_new;

        if (p->fade_done >= p->fade_total) {
            p->fading = 0;
            p->delay = p->new_delay;
        }
    } else {
        wet[0] = pingpong_read_delay(p, 0, p->delay);
        wet[1] = pingpong_read_delay(p, 1, p->delay);
    }

    /* Snapshot the inputs before writing outputs: in and out may alias. */
    in0 = (double)in[0];
    in1 = (double)in[1];
    feedback = p->feedback;

    /* Output is pure wet. */
    out[0] = (SPFLOAT)wet[0];
    out[1] = (SPFLOAT)wet[1];

    /* Write each channel history exactly once this frame. */
    slot = (size_t)(p->frames % (unsigned long long)p->cap);
    p->hist[0][slot] = in0 + feedback * wet[1];
    p->hist[1][slot] = in1 + feedback * wet[0];
    p->frames++;

    return SP_OK;
}
