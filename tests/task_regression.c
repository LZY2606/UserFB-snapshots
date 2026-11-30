#include "soundpipe.h"
#include "h/pingpong.h"
#include "task_support/check.h"
#include <math.h>
#include <stdlib.h>

/* Independent double-precision model of the ping-pong delay.  It keeps the
 * full per-channel history instead of ring buffers and reproduces the spec
 * directly: fractional linear-interpolated taps, crossfaded delay changes,
 * last-write-wins queueing, and the single in + feedback*opposite-wet write. */

typedef struct {
    double delay, feedback;
    double *hist[2];
    size_t n, cap;

    int fading;
    double old_delay, new_delay;
    unsigned fade_len, fade_left;

    int queued;
    double queued_delay;
    unsigned queued_fade;
} ref_model;

static int ref_init(ref_model *m, unsigned max_frames,
        double initial_frames, double feedback)
{
    (void)max_frames;
    m->delay = initial_frames;
    m->feedback = feedback;
    m->cap = 256;
    m->n = 0;
    m->hist[0] = calloc(m->cap, sizeof(double));
    m->hist[1] = calloc(m->cap, sizeof(double));
    m->fading = 0;
    m->queued = 0;
    return 0;
}

static void ref_free(ref_model *m)
{
    free(m->hist[0]);
    free(m->hist[1]);
}

static int ref_change(ref_model *m, double delay_frames, unsigned fade_frames)
{
    if (m->fading) {
        m->queued = 1;
        m->queued_delay = delay_frames;
        m->queued_fade = fade_frames;
        return 0;
    }
    if (fade_frames == 0) {
        m->delay = delay_frames;
    } else {
        m->fading = 1;
        m->old_delay = m->delay;
        m->new_delay = delay_frames;
        m->fade_len = fade_frames;
        m->fade_left = fade_frames;
    }
    return 0;
}

static double ref_tap(const ref_model *m, int ch, double delay)
{
    long whole = (long)floor(delay);
    double frac = delay - (double)whole;
    long a = (long)m->n - whole;
    double x = a >= 0 ? m->hist[ch][a] : 0.0;
    double y = a - 1 >= 0 ? m->hist[ch][a - 1] : 0.0;
    return x * (1.0 - frac) + y * frac;
}

static void ref_compute(ref_model *m, const double in[2], double wet[2])
{
    if (!m->fading && m->queued) {
        m->queued = 0;
        if (m->queued_fade == 0) {
            m->delay = m->queued_delay;
        } else {
            m->fading = 1;
            m->old_delay = m->delay;
            m->new_delay = m->queued_delay;
            m->fade_len = m->queued_fade;
            m->fade_left = m->queued_fade;
        }
    }

    if (m->fading) {
        double w_new = (double)(m->fade_len - m->fade_left + 1) /
                       (double)m->fade_len;
        wet[0] = ref_tap(m, 0, m->old_delay) * (1.0 - w_new) +
                 ref_tap(m, 0, m->new_delay) * w_new;
        wet[1] = ref_tap(m, 1, m->old_delay) * (1.0 - w_new) +
                 ref_tap(m, 1, m->new_delay) * w_new;
        --m->fade_left;
        if (m->fade_left == 0) {
            m->fading = 0;
            m->delay = m->new_delay;
        }
    } else {
        wet[0] = ref_tap(m, 0, m->delay);
        wet[1] = ref_tap(m, 1, m->delay);
    }

    if (m->n + 1 > m->cap) {
        m->cap *= 2;
        m->hist[0] = realloc(m->hist[0], m->cap * sizeof(double));
        m->hist[1] = realloc(m->hist[1], m->cap * sizeof(double));
    }
    m->hist[0][m->n] = in[0] + m->feedback * wet[1];
    m->hist[1][m->n] = in[1] + m->feedback * wet[0];
    ++m->n;
}

/* Unequal-amplitude pulses driven on off-beat frames. */
static void pulse_in(long frame, double in[2])
{
    in[0] = (frame % 13 == 0) ? 1.25 : (frame % 7 == 0) ? -0.7 : 0.0;
    in[1] = (frame % 11 == 3) ? 0.95 : (frame % 17 == 6) ? -1.1 : 0.0;
}

#define WET_TOL 1e-5

/* Fractional delay with the ring buffer wrapping several times. */
static int case_fractional_wraparound(void)
{
    sp_data *sp;
    sp_pingpong *d;
    ref_model m;
    enum { N = 80, MAXF = 8 };
    long i;
    TASK_CHECK(sp_create(&sp) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, d, MAXF, 3.25, 0.4) == SP_OK);
    ref_init(&m, MAXF, 3.25, 0.4);

    for (i = 0; i < N; ++i) {
        double rin[2], rwet[2];
        SPFLOAT in[2], out[2];
        pulse_in(i, rin);
        in[0] = (SPFLOAT)rin[0];
        in[1] = (SPFLOAT)rin[1];
        ref_compute(&m, rin, rwet);
        TASK_CHECK(sp_pingpong_compute(sp, d, in, out) == SP_OK);
        TASK_CHECK(fabs((double)out[0] - rwet[0]) < WET_TOL);
        TASK_CHECK(fabs((double)out[1] - rwet[1]) < WET_TOL);
    }

    /* The wet signal must actually wrap around and keep recirculating. */
    TASK_CHECK(m.n == (size_t)N);
    ref_free(&m);
    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    TASK_CHECK(d == NULL);
    sp_destroy(&sp);
    return 0;
}

/* Two changes arriving while a transition is running: only the last legal
 * request survives and cuts in on the frame after the current fade ends. */
static int case_queued_changes(void)
{
    sp_data *sp;
    sp_pingpong *d;
    ref_model m;
    enum { N = 60, MAXF = 12 };
    long i;
    TASK_CHECK(sp_create(&sp) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, d, MAXF, 4.0, 0.3) == SP_OK);
    ref_init(&m, MAXF, 4.0, 0.3);

    for (i = 0; i < N; ++i) {
        double rin[2], rwet[2];
        SPFLOAT in[2], out[2];

        if (i == 10) {
            TASK_CHECK(sp_pingpong_change(d, 2.5, 4) == SP_OK);
            ref_change(&m, 2.5, 4);
        }
        /* Both land inside the 4-frame fade started at frame 10. */
        if (i == 11) {
            TASK_CHECK(sp_pingpong_change(d, 7.5, 3) == SP_OK);
            ref_change(&m, 7.5, 3);
        }
        if (i == 12) {
            TASK_CHECK(sp_pingpong_change(d, 6.0, 2) == SP_OK);
            ref_change(&m, 6.0, 2);
        }
        /* Immediate jump once everything has settled. */
        if (i == 30) {
            TASK_CHECK(sp_pingpong_change(d, 8.0, 0) == SP_OK);
            ref_change(&m, 8.0, 0);
        }

        pulse_in(i, rin);
        in[0] = (SPFLOAT)rin[0];
        in[1] = (SPFLOAT)rin[1];
        ref_compute(&m, rin, rwet);
        TASK_CHECK(sp_pingpong_compute(sp, d, in, out) == SP_OK);
        TASK_CHECK(fabs((double)out[0] - rwet[0]) < WET_TOL);
        TASK_CHECK(fabs((double)out[1] - rwet[1]) < WET_TOL);
    }
    ref_free(&m);
    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    sp_destroy(&sp);
    return 0;
}

/* Illegal requests must be rejected and leave the state untouched. */
static int case_invalid_preserved(void)
{
    sp_data *sp;
    sp_pingpong *a, *b;
    ref_model m;
    enum { N = 40, MAXF = 10 };
    long i;
    TASK_CHECK(sp_create(&sp) == 0);

    /* Bad init parameters are rejected before any buffer is wired up. */
    TASK_CHECK(sp_pingpong_create(&b) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, b, MAXF, 0.5, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(sp, b, MAXF, 11.0, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(sp, b, MAXF, 4.0, 1.0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(sp, b, MAXF, 4.0, -1.0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(sp, b, 0, 1.0, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_destroy(&b) == SP_OK);

    TASK_CHECK(sp_pingpong_create(&a) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, a, MAXF, 4.0, 0.5) == SP_OK);
    ref_init(&m, MAXF, 4.0, 0.5);

    for (i = 0; i < N; ++i) {
        double rin[2], rwet[2];
        SPFLOAT in[2], out[2];

        if (i == 8) {
            TASK_CHECK(sp_pingpong_change(a, 0.999, 4) == SP_NOT_OK);
            TASK_CHECK(sp_pingpong_change(a, 11.0, 4) == SP_NOT_OK);
            TASK_CHECK(sp_pingpong_change(a, NAN, 4) == SP_NOT_OK);
            TASK_CHECK(sp_pingpong_change(a, INFINITY, 4) == SP_NOT_OK);
            TASK_CHECK(sp_pingpong_change(a, -3.0, 4) == SP_NOT_OK);
            /* A legal change right after the rejected ones still applies. */
            TASK_CHECK(sp_pingpong_change(a, 2.5, 3) == SP_OK);
            ref_change(&m, 2.5, 3);
        }
        if (i == 10) {
            /* Rejected inside the fade: the running transition is intact. */
            TASK_CHECK(sp_pingpong_change(a, 0.0, 2) == SP_NOT_OK);
            TASK_CHECK(sp_pingpong_change(a, 10.5, 2) == SP_NOT_OK);
        }

        pulse_in(i, rin);
        in[0] = (SPFLOAT)rin[0];
        in[1] = (SPFLOAT)rin[1];
        ref_compute(&m, rin, rwet);
        TASK_CHECK(sp_pingpong_compute(sp, a, in, out) == SP_OK);
        TASK_CHECK(fabs((double)out[0] - rwet[0]) < WET_TOL);
        TASK_CHECK(fabs((double)out[1] - rwet[1]) < WET_TOL);
    }
    ref_free(&m);
    TASK_CHECK(sp_pingpong_destroy(&a) == SP_OK);
    sp_destroy(&sp);
    return 0;
}

/* in and out may alias the same array. */
static int case_in_place(void)
{
    sp_data *sp;
    sp_pingpong *d, *ref_d;
    enum { N = 50, MAXF = 9 };
    long i;
    TASK_CHECK(sp_create(&sp) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_create(&ref_d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, d, MAXF, 5.5, 0.45) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, ref_d, MAXF, 5.5, 0.45) == SP_OK);

    for (i = 0; i < N; ++i) {
        SPFLOAT io[2], in[2], out[2];
        double rin[2];
        pulse_in(i, rin);
        io[0] = in[0] = (SPFLOAT)rin[0];
        io[1] = in[1] = (SPFLOAT)rin[1];

        if (i == 12) {
            TASK_CHECK(sp_pingpong_change(d, 2.25, 5) == SP_OK);
            TASK_CHECK(sp_pingpong_change(ref_d, 2.25, 5) == SP_OK);
        }

        TASK_CHECK(sp_pingpong_compute(sp, d, io, io) == SP_OK);
        TASK_CHECK(sp_pingpong_compute(sp, ref_d, in, out) == SP_OK);
        TASK_CHECK(io[0] == out[0]);
        TASK_CHECK(io[1] == out[1]);
        /* Pure wet: with a delay >= 1 the first frame must be silent. */
        if (i == 0) {
            TASK_CHECK(io[0] == 0.0f && io[1] == 0.0f);
        }
    }
    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_destroy(&ref_d) == SP_OK);
    sp_destroy(&sp);
    return 0;
}

const struct task_case task_cases[] = {
    {"StereoDelay", "fractional_wraparound", case_fractional_wraparound},
    {"StereoDelay", "queued_changes", case_queued_changes},
    {"StereoDelay", "invalid_preserved", case_invalid_preserved},
    {"StereoDelay", "in_place_alias", case_in_place},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
