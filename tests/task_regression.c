#include "task_support/check.h"
#include "soundpipe.h"
#include "h/pingpong.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The reference model below is written independently of modules/pingpong.c
 * and follows the same specification: two crossed delay lines, linear
 * fractional taps, a cross-faded retune, and one history write per channel
 * per frame. */
typedef struct {
    unsigned bufsize;
    double *buf[2];
    unsigned pos;
    double feedback;
    double delay;
    double target;
    int active;
    unsigned fade_total;
    unsigned fade_frame;
    int pending;
    double pending_delay;
    unsigned pending_fade;
} ref_model;

static int ref_init(ref_model *m, unsigned max_frames, double initial,
        double feedback)
{
    memset(m, 0, sizeof(*m));
    m->bufsize = max_frames + 1;
    m->buf[0] = calloc(m->bufsize, sizeof(double));
    m->buf[1] = calloc(m->bufsize, sizeof(double));
    if (m->buf[0] == NULL || m->buf[1] == NULL) return 1;
    m->feedback = feedback;
    m->delay = initial;
    m->target = initial;
    m->pending_delay = initial;
    return 0;
}

static void ref_free(ref_model *m)
{
    free(m->buf[0]);
    free(m->buf[1]);
}

static void ref_change(ref_model *m, double delay_frames,
        unsigned fade_frames)
{
    if (m->active) {
        m->pending = 1;
        m->pending_delay = delay_frames;
        m->pending_fade = fade_frames;
    } else {
        m->target = delay_frames;
        m->fade_total = fade_frames;
        m->fade_frame = 0;
        m->active = 1;
        m->pending = 0;
    }
}

static double ref_tap(ref_model *m, int ch, double frames)
{
    double kf = floor(frames);
    double frac = frames - kf;
    unsigned k = (unsigned)kf % m->bufsize;
    unsigned i0 = (m->pos + m->bufsize - k) % m->bufsize;
    double x0 = m->buf[ch][i0];
    if (frac == 0.0) return x0;
    unsigned i1 = (i0 + m->bufsize - 1) % m->bufsize;
    return x0 * (1.0 - frac) + m->buf[ch][i1] * frac;
}

static void ref_compute(ref_model *m, const double in[2], double out[2])
{
    double wet[2];
    int ch;
    if (m->active) {
        double w = 1.0;
        m->fade_frame++;
        if (m->fade_total > 0) {
            w = (double)m->fade_frame / (double)m->fade_total;
            if (w > 1.0) w = 1.0;
        }
        for (ch = 0; ch < 2; ch++) {
            wet[ch] = ref_tap(m, ch, m->delay) * (1.0 - w) +
                ref_tap(m, ch, m->target) * w;
        }
        if (m->fade_total == 0 || m->fade_frame >= m->fade_total) {
            m->delay = m->target;
            m->active = 0;
            if (m->pending) {
                m->target = m->pending_delay;
                m->fade_total = m->pending_fade;
                m->fade_frame = 0;
                m->active = 1;
                m->pending = 0;
            }
        }
    } else {
        for (ch = 0; ch < 2; ch++) wet[ch] = ref_tap(m, ch, m->delay);
    }
    out[0] = wet[0];
    out[1] = wet[1];
    m->buf[0][m->pos] = in[0] + m->feedback * wet[1];
    m->buf[1][m->pos] = in[1] + m->feedback * wet[0];
    m->pos = (m->pos + 1) % m->bufsize;
}

/* Unequal-amplitude off-beat pulse train so each channel is distinguishable. */
static void fill_pattern(double in[][2], int frames, double la, double ra,
        int lperiod, int roffset, int rperiod)
{
    int i;
    for (i = 0; i < frames; i++) {
        in[i][0] = (i % lperiod == 0) ? la : 0.0;
        in[i][1] = (i % rperiod == roffset) ? ra : 0.0;
    }
}

struct change_ev {
    int frame;
    double delay;
    unsigned fade;
    int valid;
};

struct plan {
    unsigned max_frames;
    double initial;
    double feedback;
    int frames;
    const struct change_ev *ev;
    int nev;
    const double (*input)[2];
};

static int run_plan(const struct plan *pl)
{
    sp_data *s = NULL;
    sp_pingpong *d = NULL;
    ref_model m;
    int i;
    int ev = 0;

    TASK_CHECK(sp_create(&s) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, d, pl->max_frames, pl->initial,
                pl->feedback) == SP_OK);
    TASK_CHECK(ref_init(&m, pl->max_frames, pl->initial,
                pl->feedback) == 0);

    for (i = 0; i < pl->frames; i++) {
        while (ev < pl->nev && pl->ev[ev].frame == i) {
            int r = sp_pingpong_change(d, pl->ev[ev].delay,
                    pl->ev[ev].fade);
            TASK_CHECK(r == (pl->ev[ev].valid ? SP_OK : SP_NOT_OK));
            if (pl->ev[ev].valid) {
                ref_change(&m, pl->ev[ev].delay, pl->ev[ev].fade);
            }
            ev++;
        }
        {
            SPFLOAT bin[2];
            SPFLOAT bout[2];
            double expected[2];
            bin[0] = (SPFLOAT)pl->input[i][0];
            bin[1] = (SPFLOAT)pl->input[i][1];
            TASK_CHECK(sp_pingpong_compute(s, d, bin, bout) == SP_OK);
            ref_compute(&m, pl->input[i], expected);
            TASK_CHECK(fabs((double)bout[0] - expected[0]) < 1e-5);
            TASK_CHECK(fabs((double)bout[1] - expected[1]) < 1e-5);
        }
    }

    ref_free(&m);
    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    TASK_CHECK(d == NULL);
    sp_destroy(&s);
    return 0;
}

/* Integer delay with unequal impulses, checking the crossed feedback and
 * that the history is written exactly once per channel. */
static int case_impulse_unequal(void)
{
    enum { N = 30 };
    static double in[N][2];
    struct plan pl;
    int i;
    for (i = 0; i < N; i++) {
        in[i][0] = 0.0;
        in[i][1] = 0.0;
    }
    in[0][0] = 1.0;
    in[3][1] = -0.7;
    in[13][0] = 0.35;
    in[16][1] = 0.2;
    pl.max_frames = 10;
    pl.initial = 3.0;
    pl.feedback = 0.5;
    pl.frames = N;
    pl.ev = NULL;
    pl.nev = 0;
    pl.input = in;
    TASK_CHECK(run_plan(&pl) == 0);
    return 0;
}

/* Fractional delay combined with many ring-buffer wraps. */
static int case_fractional_wrap(void)
{
    enum { N = 70 };
    static double in[N][2];
    static const struct change_ev ev[] = {
        {99, 0.0, 0, 0}
    };
    struct plan pl;
    fill_pattern(in, N, 0.83, -0.61, 11, 3, 9);
    pl.max_frames = 9;
    pl.initial = 4.5;
    pl.feedback = 0.35;
    pl.frames = N;
    pl.ev = ev;
    pl.nev = 0;
    pl.input = in;
    TASK_CHECK(run_plan(&pl) == 0);
    return 0;
}

/* A plain ramp from one fractional delay to another keeps the old tail
 * audible while both taps read the same history. */
static int case_ramp_fade(void)
{
    enum { N = 44 };
    static double in[N][2];
    static const struct change_ev ev[] = {
        {8, 7.5, 6, 1}
    };
    struct plan pl;
    fill_pattern(in, N, 0.92, -0.44, 6, 2, 5);
    pl.max_frames = 16;
    pl.initial = 2.25;
    pl.feedback = 0.4;
    pl.frames = N;
    pl.ev = ev;
    pl.nev = 1;
    pl.input = in;
    TASK_CHECK(run_plan(&pl) == 0);
    return 0;
}

/* Several changes during one transition: only the last legal request is
 * kept, then it starts on the frame after the current ramp completes. */
static int case_queued_changes(void)
{
    enum { N = 46 };
    static double in[N][2];
    static const struct change_ev ev[] = {
        {5, 6.0, 5, 1},
        {7, 3.5, 2, 1},   /* queued */
        {8, 4.25, 3, 1},  /* replaces the queue */
        {9, 0.5, 1, 0},   /* invalid: queue must survive */
        {10, 13.0, 1, 0}, /* above max_frames: invalid */
        {11, NAN, 2, 0},  /* non-finite: invalid */
        {13, 2.5, 4, 1},  /* queued during the second ramp */
        {14, 0.0, 0, 0},  /* invalid: second queue must survive */
        {15, 12.5, 2, 0}  /* > max_frames: invalid */
    };
    struct plan pl;
    fill_pattern(in, N, 0.77, 0.52, 7, 4, 6);
    pl.max_frames = 12;
    pl.initial = 2.0;
    pl.feedback = 0.3;
    pl.frames = N;
    pl.ev = ev;
    pl.nev = (int)(sizeof(ev) / sizeof(ev[0]));
    pl.input = in;
    TASK_CHECK(run_plan(&pl) == 0);
    return 0;
}

/* Invalid requests return SP_NOT_OK without touching the running state,
 * including the queue, and a later zero-fade change applies immediately. */
static int case_invalid_preserved(void)
{
    enum { N = 32 };
    static double in[N][2];
    static const struct change_ev ev[] = {
        {2, 0.0, 0, 0},
        {3, 9.0, 2, 0},
        {4, NAN, 0, 0},
        {5, -INFINITY, 1, 0},
        {6, INFINITY, 1, 0},
        {7, 3.0, 0, 1}
    };
    struct plan pl;
    fill_pattern(in, N, 0.9, -0.5, 8, 3, 7);
    pl.max_frames = 8;
    pl.initial = 3.0;
    pl.feedback = 0.25;
    pl.frames = N;
    pl.ev = ev;
    pl.nev = (int)(sizeof(ev) / sizeof(ev[0]));
    pl.input = in;
    TASK_CHECK(run_plan(&pl) == 0);
    return 0;
}

/* Rejected init arguments must leave an initialized module untouched. */
static int case_invalid_init_preserved(void)
{
    enum { N = 24 };
    double in[N][2];
    sp_data *s = NULL;
    sp_pingpong *d = NULL;
    ref_model m;
    int i;

    fill_pattern(in, N, 0.8, -0.46, 7, 2, 5);
    TASK_CHECK(sp_create(&s) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 9, 4.25, 0.33) == SP_OK);
    TASK_CHECK(ref_init(&m, 9, 4.25, 0.33) == 0);

    /* every rejected init must be a no-op on the live module */
    TASK_CHECK(sp_pingpong_init(s, d, 0, 4.25, 0.33) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 9, 0.5, 0.33) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 9, 9.5, 0.33) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 9, 4.25, 1.0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 9, 4.25, -1.0) == SP_NOT_OK);

    for (i = 0; i < N; i++) {
        SPFLOAT bin[2];
        SPFLOAT bout[2];
        double expected[2];
        bin[0] = (SPFLOAT)in[i][0];
        bin[1] = (SPFLOAT)in[i][1];
        TASK_CHECK(sp_pingpong_compute(s, d, bin, bout) == SP_OK);
        ref_compute(&m, in[i], expected);
        TASK_CHECK(fabs((double)bout[0] - expected[0]) < 1e-5);
        TASK_CHECK(fabs((double)bout[1] - expected[1]) < 1e-5);
    }

    ref_free(&m);
    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    sp_destroy(&s);
    return 0;
}

/* in and out may alias: passing the same array must match a run with
 * separate input and output arrays. */
static int case_inplace_alias(void)
{
    enum { N = 52 };
    sp_data *s = NULL;
    sp_pingpong *sep = NULL;
    sp_pingpong *ali = NULL;
    ref_model m;
    int i;

    TASK_CHECK(sp_create(&s) == 0);
    TASK_CHECK(sp_pingpong_create(&sep) == SP_OK);
    TASK_CHECK(sp_pingpong_create(&ali) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, sep, 16, 3.75, 0.45) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, ali, 16, 3.75, 0.45) == SP_OK);
    TASK_CHECK(ref_init(&m, 16, 3.75, 0.45) == 0);

    for (i = 0; i < N; i++) {
        double ref_in[2];
        SPFLOAT in[2];
        SPFLOAT out[2];
        SPFLOAT both[2];
        double expected[2];

        if (i == 6) {
            TASK_CHECK(sp_pingpong_change(sep, 6.5, 5) == SP_OK);
            TASK_CHECK(sp_pingpong_change(ali, 6.5, 5) == SP_OK);
            ref_change(&m, 6.5, 5);
        }
        if (i == 12) {
            TASK_CHECK(sp_pingpong_change(sep, 1.25, 2) == SP_OK);
            TASK_CHECK(sp_pingpong_change(ali, 1.25, 2) == SP_OK);
            ref_change(&m, 1.25, 2);
        }

        ref_in[0] = (i % 6 == 0) ? 0.86 : 0.0;
        ref_in[1] = (i % 5 == 3) ? -0.38 : 0.0;
        in[0] = (SPFLOAT)ref_in[0];
        in[1] = (SPFLOAT)ref_in[1];
        both[0] = in[0];
        both[1] = in[1];

        TASK_CHECK(sp_pingpong_compute(s, sep, in, out) == SP_OK);
        TASK_CHECK(sp_pingpong_compute(s, ali, both, both) == SP_OK);
        TASK_CHECK(out[0] == both[0]);
        TASK_CHECK(out[1] == both[1]);
        ref_compute(&m, ref_in, expected);
        TASK_CHECK(fabs((double)out[0] - expected[0]) < 1e-5);
        TASK_CHECK(fabs((double)out[1] - expected[1]) < 1e-5);
    }

    ref_free(&m);
    TASK_CHECK(sp_pingpong_destroy(&sep) == SP_OK);
    TASK_CHECK(sp_pingpong_destroy(&ali) == SP_OK);
    sp_destroy(&s);
    return 0;
}

/* Off-grid automation: a change every few frames, forcing requests to queue
 * behind running transitions and delays to stay fractional. */
static int case_offbeat_automation(void)
{
    enum { N = 64 };
    static double in[N][2];
    static const struct change_ev ev[] = {
        {2, 3.25, 3, 1},
        {6, 7.75, 4, 1},
        {10, 5.5, 2, 1},
        {15, 2.0, 5, 1},
        {21, 8.5, 3, 1},
        {27, 4.75, 4, 1},
        {33, 6.25, 2, 1},
        {39, 3.5, 6, 1},
        {47, 7.0, 3, 1},
        {55, 2.75, 4, 1}
    };
    struct plan pl;
    fill_pattern(in, N, 0.95, -0.49, 9, 2, 7);
    pl.max_frames = 20;
    pl.initial = 4.0;
    pl.feedback = 0.55;
    pl.frames = N;
    pl.ev = ev;
    pl.nev = (int)(sizeof(ev) / sizeof(ev[0]));
    pl.input = in;
    TASK_CHECK(run_plan(&pl) == 0);
    return 0;
}

/* Both bounds of the legal delay range and a zero-fade jump. */
static int case_delay_bounds(void)
{
    enum { N = 36 };
    static double in[N][2];
    static const struct change_ev ev[] = {
        {4, 20.0, 0, 1},
        {12, 1.0, 0, 1},
        {20, 2.5, 1, 1},
        {21, 20.5, 0, 0}
    };
    struct plan pl;
    fill_pattern(in, N, 0.72, -0.55, 5, 1, 4);
    pl.max_frames = 20;
    pl.initial = 20.0;
    pl.feedback = 0.2;
    pl.frames = N;
    pl.ev = ev;
    pl.nev = (int)(sizeof(ev) / sizeof(ev[0]));
    pl.input = in;
    TASK_CHECK(run_plan(&pl) == 0);
    return 0;
}

/* Hand-derived tail: a single left impulse with delay 4, then a 2-frame
 * retune to delay 5 on frame 5. The tail must survive inside the history
 * and each round trip must appear exactly once. */
static int case_tail_hand_derived(void)
{
    enum { N = 24 };
    sp_data *s = NULL;
    sp_pingpong *d = NULL;
    int i;

    TASK_CHECK(sp_create(&s) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 16, 4.0, 0.5) == SP_OK);

    for (i = 0; i < N; i++) {
        SPFLOAT in[2] = {0.0f, 0.0f};
        SPFLOAT out[2] = {0.0f, 0.0f};
        double want[2] = {0.0, 0.0};
        if (i == 0) in[0] = 1.0f;
        if (i == 5) TASK_CHECK(sp_pingpong_change(d, 5.0, 2) == SP_OK);
        switch (i) {
            case 4: want[0] = 1.0; break;       /* initial tap, delay 4 */
            case 5: want[0] = 0.5; break;       /* 1/2 of the new tap */
            case 9: want[1] = 0.5; break;       /* crossed feedback */
            case 10: want[1] = 0.25; break;     /* crossed again */
            case 14: want[0] = 0.25; break;     /* ping back again */
            case 15: want[0] = 0.125; break;
            case 19: want[1] = 0.125; break;
            case 20: want[1] = 0.0625; break;
            default: break;
        }
        TASK_CHECK(sp_pingpong_compute(s, d, in, out) == SP_OK);
        TASK_CHECK(fabs((double)out[0] - want[0]) < 1e-6);
        TASK_CHECK(fabs((double)out[1] - want[1]) < 1e-6);
    }

    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    sp_destroy(&s);
    return 0;
}

const struct task_case task_cases[] = {
    {"StereoDelay", "impulse_unequal", case_impulse_unequal},
    {"StereoDelay", "fractional_wrap", case_fractional_wrap},
    {"StereoDelay", "ramp_fade", case_ramp_fade},
    {"StereoDelay", "queued_changes", case_queued_changes},
    {"StereoDelay", "invalid_preserved", case_invalid_preserved},
    {"StereoDelay", "invalid_init_preserved", case_invalid_init_preserved},
    {"StereoDelay", "inplace_alias", case_inplace_alias},
    {"StereoDelay", "offbeat_automation", case_offbeat_automation},
    {"StereoDelay", "delay_bounds", case_delay_bounds},
    {"StereoDelay", "tail_hand_derived", case_tail_hand_derived}
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
