/*
 * task_regression.c - StereoDelay regression group for the sp_pingpong module.
 *
 * Every case drives the module one frame at a time and compares the pure wet
 * stereo output against an independent double-precision reference model that
 * implements the same spec: per-channel history, linear interpolation at
 * fractional delays, cross-channel feedback writes, and the fade/queue
 * automation rules.
 *
 * Coverage:
 *   1. Unequal-amplitude stereo pulses, integer ping-pong routing, tail.
 *   2. Fractional reads, circular-buffer wrap around max_frames, boundary
 *      delays, two changes inside one fade, invalid requests, aliased I/O.
 *   3. The canonical beat-automation queue: two changes during a transition
 *      (last legal wins) plus an illegal request that must not corrupt it.
 *   4. in[2] == out[2] aliasing vs. separate arrays (bit-identical wet).
 *   5. The 120 BPM -> 103 BPM tempo change at 48 kHz: the new quarter-note
 *      delay (27961.165... frames) lands between two samples, with a
 *      mid-fade queued retempo, compared over 60000 frames.
 *   6. API lifecycle and parameter validation / state preservation.
 */

#include "../task_support/check.h"

#include "soundpipe.h"
#include "h/pingpong.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define PP_TOL 1.0e-6

/* ------------------------------------------------------------------ */
/* Independent reference model                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    double delay;          /* settled delay in frames */
    int fading;            /* a crossfade is currently scheduled/running */
    double old_delay;
    double new_delay;
    unsigned total;        /* fade length N */
    unsigned done;         /* fade frames already emitted */
    int pending;           /* last legal request parked mid-fade */
    double pend_delay;
    unsigned pend_fade;
} RefDelay;

static void ref_init(RefDelay *r, double initial)
{
    memset(r, 0, sizeof(*r));
    r->delay = initial;
    r->old_delay = initial;
    r->new_delay = initial;
    r->pend_delay = initial;
}

/* Apply one legal automation request. Illegal calls are filtered by the
 * caller (the module's SP_NOT_OK result is asserted there). */
static void ref_change(RefDelay *r, double delay, unsigned fade)
{
    if (r->fading) {
        r->pending = 1;
        r->pend_delay = delay;
        r->pend_fade = fade;
    } else if (fade == 0) {
        r->delay = delay;
    } else {
        r->fading = 1;
        r->old_delay = r->delay;
        r->new_delay = delay;
        r->total = fade;
        r->done = 0;
    }
}

/* Fractional tap: (1-f)*h[i-k] + f*h[i-k-1], zero before time zero. */
static double ref_tap(const double *h, int i, double delay)
{
    double whole = floor(delay);
    long k = (long)whole;
    double frac = delay - whole;
    long a = (long)i - k;
    double near_smp = (a >= 0) ? h[a] : 0.0;
    double far_smp = (a > 0) ? h[a - 1] : 0.0;
    return near_smp * (1.0 - frac) + far_smp * frac;
}

/* Produce the expected wet pair for frame i and commit history row i once
 * per channel: own input + feedback times the opposite channel's wet. */
static void ref_frame(RefDelay *r, double *h0, double *h1, int i,
        double in0, double in1, double feedback, double wet[2])
{
    double *h[2];

    if (!r->fading && r->pending) {
        r->old_delay = r->delay;
        r->new_delay = r->pend_delay;
        r->total = r->pend_fade;
        r->done = 0;
        r->fading = (r->pend_fade > 0);
        if (r->pend_fade == 0) {
            r->delay = r->pend_delay;
        }
        r->pending = 0;
    }

    h[0] = h0;
    h[1] = h1;

    if (r->fading) {
        double weight_new, weight_old;
        r->done++;
        weight_new = (double)r->done / (double)r->total;
        weight_old = 1.0 - weight_new;
        wet[0] = ref_tap(h[0], i, r->old_delay) * weight_old
               + ref_tap(h[0], i, r->new_delay) * weight_new;
        wet[1] = ref_tap(h[1], i, r->old_delay) * weight_old
               + ref_tap(h[1], i, r->new_delay) * weight_new;
        if (r->done >= r->total) {
            r->fading = 0;
            r->delay = r->new_delay;
        }
    } else {
        wet[0] = ref_tap(h[0], i, r->delay);
        wet[1] = ref_tap(h[1], i, r->delay);
    }

    h0[i] = in0 + feedback * wet[1];
    h1[i] = in1 + feedback * wet[0];
}

typedef struct {
    int frame;
    double delay;
    unsigned fade;
    int expect;            /* SP_OK or SP_NOT_OK */
} Event;

/* Run every event scheduled for frame i, assert the module return code and
 * mirror only accepted requests into the reference. */
#define RUN_EVENTS(ev_table, n_ev, i, mod, ref)                                    \
    do {                                                                           \
        int _e;                                                                    \
        for (_e = 0; _e < (n_ev); ++_e) {                                         \
            const Event *_ev = &(ev_table)[_e];                                    \
            int _rc;                                                               \
            if (_ev->frame != (i)) {                                               \
                continue;                                                          \
            }                                                                      \
            _rc = sp_pingpong_change((mod), _ev->delay, _ev->fade);                \
            TASK_CHECK(_rc == _ev->expect);                                       \
            if (_rc == SP_OK) {                                                    \
                ref_change((ref), _ev->delay, _ev->fade);                           \
            }                                                                      \
        }                                                                          \
    } while (0)

#define CHECK_WET(data, wet, maxerr)                                                \
    do {                                                                           \
        double _e0 = fabs((double)(data)[0] - (wet)[0]);                           \
        double _e1 = fabs((double)(data)[1] - (wet)[1]);                           \
        if (_e0 > (maxerr)) (maxerr) = _e0;                                        \
        if (_e1 > (maxerr)) (maxerr) = _e1;                                        \
        TASK_CHECK(_e0 <= PP_TOL);                                                 \
        TASK_CHECK(_e1 <= PP_TOL);                                                 \
    } while (0)

/* ------------------------------------------------------------------ */
/* Case 1: unequal pulses, exact ping-pong routing, decaying tail       */
/* ------------------------------------------------------------------ */

static int case_routing(void)
{
    sp_data *s;
    sp_pingpong *d;
    enum { N = 20 };
    double h0[N] = {0.0}, h1[N] = {0.0};
    RefDelay ref;
    double maxerr = 0.0, tail_peak = 0.0;
    int i;

    TASK_CHECK(sp_create(&s) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 8, 2.0, 0.5) == SP_OK);
    ref_init(&ref, 2.0);

    for (i = 0; i < N; ++i) {
        SPFLOAT data[2] = {0.0f, 0.0f};
        double din0, din1, wet[2];

        /* Unequal-amplitude pulses on different channels/frames. */
        if (i == 0) {
            data[0] = (SPFLOAT)0.9;
        }
        if (i == 1) {
            data[1] = (SPFLOAT)-0.6;
        }
        din0 = (double)data[0];
        din1 = (double)data[1];

        ref_frame(&ref, h0, h1, i, din0, din1, 0.5, wet);
        TASK_CHECK(sp_pingpong_compute(s, d, data, data) == SP_OK);
        CHECK_WET(data, wet, maxerr);

        /* Sample-accurate routing of the first bounces (delay = 2). */
        if (i == 2) {
            TASK_CHECK(fabs((double)data[0] - 0.9) < 1.0e-7);
            TASK_CHECK(data[1] == 0.0f);
        }
        if (i == 3) {
            TASK_CHECK(fabs((double)data[1] + 0.6) < 1.0e-7);
        }
        if (i == 4) {
            /* L pulse 0.9 -> L at i=2 -> cross write 0.45 -> R at i=4. */
            TASK_CHECK(fabs((double)data[1] - 0.45) < 1.0e-7);
        }
        if (i == 5) {
            /* R pulse -0.6 -> R at i=3 -> cross write -0.3 -> L at i=5. */
            TASK_CHECK(fabs((double)data[0] + 0.3) < 1.0e-7);
        }
        if (i == 6) {
            TASK_CHECK(fabs((double)data[0] - 0.225) < 1.0e-7);
        }
        if (i == 7) {
            TASK_CHECK(fabs((double)data[1] + 0.15) < 1.0e-7);
        }
        if (i >= 12) {
            double peak = fabs((double)data[0]);
            if (fabs((double)data[1]) > peak) {
                peak = fabs((double)data[1]);
            }
            if (peak > tail_peak) {
                tail_peak = peak;
            }
        }
    }

    /* The tail must keep ringing instead of being cleared by automation. */
    TASK_CHECK(tail_peak > 1.0e-3);
    printf("CASE_DETAIL routing frames=%d maxerr=%.3e tail_peak=%.6f\n",
            N, maxerr, tail_peak);

    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    TASK_CHECK(sp_destroy(&s) == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case 2: fractional reads + ring wrap + automation queue + invalid   */
/* ------------------------------------------------------------------ */

static int case_fractional_wrap(void)
{
    sp_data *s;
    sp_pingpong *d;
    enum { N = 260 };
    double h0[N] = {0.0}, h1[N] = {0.0};
    RefDelay ref;
    static const Event events[] = {
        { 20,   9.25,  8, SP_OK},   /* fractional fade */
        { 40,  12.00,  0, SP_OK},   /* immediate jump at max_frames */
        { 60,  11.75,  4, SP_OK},   /* fractional near the ring edge */
        { 90,   0.50,  0, SP_NOT_OK},/* below minimum delay */
        { 91,  13.00,  0, SP_NOT_OK},/* above max_frames (12) */
        { 93,  12.0001, 0, SP_NOT_OK},/* just over max_frames */
        {120,   3.3333333333333335, 0, SP_OK},/* fractional immediate */
        {150,   1.50, 12, SP_OK}    /* fade while pulse train still runs */
    };
    enum { NEV = sizeof(events) / sizeof(events[0]) };
    double maxerr = 0.0, tail_peak = 0.0;
    int i;

    TASK_CHECK(sp_create(&s) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 12, 2.5, 0.4) == SP_OK);
    ref_init(&ref, 2.5);

    for (i = 0; i < N; ++i) {
        SPFLOAT data[2] = {0.0f, 0.0f};
        double din0, din1, wet[2];

        RUN_EVENTS(events, NEV, i, d, &ref);

        /* A NaN request must be rejected without touching state. */
        if (i == 92) {
            TASK_CHECK(sp_pingpong_change(d, NAN, 1) == SP_NOT_OK);
        }

        /* Unequal-amplitude pulse pattern (different periods per channel). */
        if (i == 0) {
            data[0] = (SPFLOAT)1.0;
        } else if (i % 7 == 0) {
            data[0] = (SPFLOAT)0.6;
        }
        if (i == 4) {
            data[1] = (SPFLOAT)-0.8;
        } else if (i % 5 == 2) {
            data[1] = (SPFLOAT)-0.5;
        }
        if (i >= 170) {
            data[0] = 0.0f;
            data[1] = 0.0f;
        }

        din0 = (double)data[0];
        din1 = (double)data[1];

        ref_frame(&ref, h0, h1, i, din0, din1, 0.4, wet);
        TASK_CHECK(sp_pingpong_compute(s, d, data, data) == SP_OK);
        CHECK_WET(data, wet, maxerr);

        if (i >= 172 && i <= 200) {
            double peak = fabs((double)data[0]);
            if (fabs((double)data[1]) > peak) {
                peak = fabs((double)data[1]);
            }
            if (peak > tail_peak) {
                tail_peak = peak;
            }
        }
    }

    /* Post-input echoes must still be present (history was not cleared). */
    TASK_CHECK(tail_peak > 1.0e-3);
    printf("CASE_DETAIL fractional_wrap frames=%d maxerr=%.3e tail_peak=%.6f\n",
            N, maxerr, tail_peak);

    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    TASK_CHECK(sp_destroy(&s) == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case 3: transition queue with two changes mid-fade + invalid call   */
/* ------------------------------------------------------------------ */

static int case_transition_queue(void)
{
    sp_data *s;
    sp_pingpong *d;
    enum { N = 26 };
    double h0[N] = {0.0}, h1[N] = {0.0};
    RefDelay ref;
    static const Event events[] = {
        /* Canonical sequence from the module entry probe: fade 2.0 -> 3.5. */
        { 5, 3.5, 3, SP_OK},
        /* Change while fade frame 1 has elapsed: parked as 4.5/2. */
        { 6, 4.5, 2, SP_OK},
        /* Another change mid-fade replaces the parked request: 1.5/2. */
        { 7, 1.5, 2, SP_OK},
        /* Illegal (delay < 1): must not overwrite the parked 1.5/2. */
        { 7, 0.5, 1, SP_NOT_OK},
        /* After the canonical transition settles at 1.5: new fade, then a
         * second legal request in the same frame parks behind it. */
        {14, 2.25, 3, SP_OK},
        {14, 5.5, 1, SP_OK},
        /* Immediate retempo after the queued one-frame switch settles. */
        {20, 1.0, 0, SP_OK},
        /* Illegal above max_frames (6): state stays at delay 1.0. */
        {21, 9.0, 2, SP_NOT_OK}
    };
    enum { NEV = sizeof(events) / sizeof(events[0]) };
    double maxerr = 0.0;
    int i;

    TASK_CHECK(sp_create(&s) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 6, 2.0, 0.35) == SP_OK);
    ref_init(&ref, 2.0);

    for (i = 0; i < N; ++i) {
        SPFLOAT data[2];
        double din0, din1, wet[2];

        RUN_EVENTS(events, NEV, i, d, &ref);

        /* Same unequal-pulse automation as the entry probe. */
        data[0] = (i % 5 == 0) ? (SPFLOAT)0.8 : 0.0f;
        data[1] = (i % 3 == 2) ? (SPFLOAT)-0.47 : 0.0f;
        din0 = (double)data[0];
        din1 = (double)data[1];

        ref_frame(&ref, h0, h1, i, din0, din1, 0.35, wet);
        TASK_CHECK(sp_pingpong_compute(s, d, data, data) == SP_OK);
        CHECK_WET(data, wet, maxerr);
    }

    printf("CASE_DETAIL transition_queue frames=%d maxerr=%.3e\n", N, maxerr);

    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    TASK_CHECK(sp_destroy(&s) == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case 4: in[2] and out[2] aliasing the same array                    */
/* ------------------------------------------------------------------ */

static int case_inout_alias(void)
{
    sp_data *s;
    sp_pingpong *d_separate;
    sp_pingpong *d_alias;
    enum { N = 120 };
    double h0[N] = {0.0}, h1[N] = {0.0};
    RefDelay ref;
    double maxerr = 0.0;
    int i;

    TASK_CHECK(sp_create(&s) == 0);
    TASK_CHECK(sp_pingpong_create(&d_separate) == SP_OK);
    TASK_CHECK(sp_pingpong_create(&d_alias) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, d_separate, 16, 3.25, 0.45) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, d_alias, 16, 3.25, 0.45) == SP_OK);
    ref_init(&ref, 3.25);

    for (i = 0; i < N; ++i) {
        SPFLOAT in[2] = {0.0f, 0.0f};
        SPFLOAT out[2] = {0.0f, 0.0f};
        SPFLOAT aliased[2] = {0.0f, 0.0f};
        double il, ir, din[2], wet[2];

        if (i == 0) {
            il = 0.8;
        } else if (i % 6 == 0) {
            il = 0.4;
        } else {
            il = 0.0;
        }
        if (i == 2) {
            ir = -0.9;
        } else if (i % 4 == 1) {
            ir = -0.3;
        } else {
            ir = 0.0;
        }

        in[0] = aliased[0] = (SPFLOAT)il;
        in[1] = aliased[1] = (SPFLOAT)ir;
        din[0] = (double)in[0];
        din[1] = (double)in[1];

        if (i == 30) {
            TASK_CHECK(sp_pingpong_change(d_separate, 7.5, 5) == SP_OK);
            TASK_CHECK(sp_pingpong_change(d_alias, 7.5, 5) == SP_OK);
            ref_change(&ref, 7.5, 5);
        }

        ref_frame(&ref, h0, h1, i, din[0], din[1], 0.45, wet);

        TASK_CHECK(sp_pingpong_compute(s, d_separate, in, out) == SP_OK);
        TASK_CHECK(sp_pingpong_compute(s, d_alias, aliased, aliased) == SP_OK);

        /* Aliased and separate renderings must be bit-identical. */
        TASK_CHECK(out[0] == aliased[0]);
        TASK_CHECK(out[1] == aliased[1]);
        CHECK_WET(out, wet, maxerr);
    }

    printf("CASE_DETAIL inout_alias frames=%d maxerr=%.3e\n", N, maxerr);

    TASK_CHECK(sp_pingpong_destroy(&d_separate) == SP_OK);
    TASK_CHECK(sp_pingpong_destroy(&d_alias) == SP_OK);
    TASK_CHECK(sp_destroy(&s) == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case 5: 120 BPM -> 103 BPM beat change with fractional delay        */
/* ------------------------------------------------------------------ */

static int case_bpm_tempo_change(void)
{
    enum { SR = 48000, N = 60000, MAXF = 30000 };
    /* 120 BPM quarter note: 60/120 s * 48000 = 24000 frames (integer).
     * 103 BPM quarter note: 60/103 s * 48000 = 27961.165... frames, which
     * sits between two adjacent delay-line samples. */
    const double d_120 = 60.0 / 120.0 * (double)SR;
    const double d_103 = 60.0 / 103.0 * (double)SR;
    /* Off-beat (half-beat offset at 120 BPM) unequal-amplitude pulses. */
    static const int l_frames[5] = {0, 12000, 24000, 36000, 48000};
    static const double l_amp[5] = {1.0, 0.55, 0.8, 0.35, 0.7};
    static const int r_frames[5] = {6000, 18000, 30000, 42000, 54000};
    static const double r_amp[5] = {-0.7, -0.3, -0.9, -0.45, -0.6};
    static const Event events[] = {
        /* Section switch at frame 30000: crossfade onto the fractional
         * 103 BPM delay over 2000 frames. */
        {30000, 27961.16504854369, 2000, SP_OK},
        /* Mid-fade retempo request is parked (last legal request); it
         * switches in on frame 32000 with its own 500-frame fade. */
        {31000, 20000.0, 500, SP_OK}
    };
    enum { NEV = sizeof(events) / sizeof(events[0]) };

    sp_data *s;
    sp_pingpong *d;
    double *h0, *h1;
    RefDelay ref;
    double maxerr = 0.0;
    int i, k;

    TASK_CHECK(d_120 == 24000.0);
    TASK_CHECK(d_103 > 27961.0 && d_103 < 27962.0);
    TASK_CHECK(d_103 <= (double)MAXF);

    TASK_CHECK(sp_create(&s) == 0);
    s->sr = SR;
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(sp_pingpong_init(s, d, MAXF, d_120, 0.42) == SP_OK);
    ref_init(&ref, d_120);

    h0 = (double *)calloc((size_t)N, sizeof(double));
    h1 = (double *)calloc((size_t)N, sizeof(double));
    TASK_CHECK(h0 != NULL && h1 != NULL);

    for (i = 0; i < N; ++i) {
        SPFLOAT data[2] = {0.0f, 0.0f};
        double din0, din1, wet[2];

        RUN_EVENTS(events, NEV, i, d, &ref);

        for (k = 0; k < 5; ++k) {
            if (i == l_frames[k]) {
                data[0] = (SPFLOAT)l_amp[k];
            }
            if (i == r_frames[k]) {
                data[1] = (SPFLOAT)r_amp[k];
            }
        }
        din0 = (double)data[0];
        din1 = (double)data[1];

        ref_frame(&ref, h0, h1, i, din0, din1, 0.42, wet);
        TASK_CHECK(sp_pingpong_compute(s, d, data, data) == SP_OK);
        CHECK_WET(data, wet, maxerr);
    }

    printf("CASE_DETAIL bpm_change 120=%.3f 103=%.6f frames=%d maxerr=%.3e\n",
            d_120, d_103, N, maxerr);
    TASK_CHECK(maxerr <= PP_TOL);

    free(h0);
    free(h1);
    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    TASK_CHECK(sp_destroy(&s) == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case 6: lifecycle, return codes and invalid-parameter preservation  */
/* ------------------------------------------------------------------ */

static int case_lifecycle(void)
{
    sp_data *s;
    sp_pingpong *d = NULL;
    SPFLOAT in[2] = {1.0f, 0.0f};
    SPFLOAT out[2] = {0.0f, 0.0f};
    SPFLOAT alias[2] = {1.0f, 0.0f};

    TASK_CHECK(sp_pingpong_create(NULL) == SP_NOT_OK);

    TASK_CHECK(sp_create(&s) == 0);
    TASK_CHECK(sp_pingpong_create(&d) == SP_OK);
    TASK_CHECK(d != NULL);

    /* Illegal init arguments are rejected. */
    TASK_CHECK(sp_pingpong_init(s, d, 0, 2.0, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 8, 0.5, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 8, 9.0, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 8, NAN, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 8, 2.0, 1.0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 8, 2.0, -1.0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 8, 2.0, 1.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, d, 8, 2.0, NAN) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(s, NULL, 8, 2.0, 0.5) == SP_NOT_OK);

    /* A valid init after rejected ones leaves a working module at d=2. */
    TASK_CHECK(sp_pingpong_init(s, d, 8, 2.0, 0.5) == SP_OK);

    /* Illegal change requests leave the delay state at 2.0. */
    TASK_CHECK(sp_pingpong_change(NULL, 2.0, 0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_change(d, 0.5, 0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_change(d, 9.0, 0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_change(d, NAN, 0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_change(d, INFINITY, 0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_change(d, 2.0, 10) == SP_OK); /* legal arm */
    /* An illegal request while the fade is armed must not queue over it. */
    TASK_CHECK(sp_pingpong_change(d, 0.25, 0) == SP_NOT_OK);

    /* NULL compute arguments are rejected. */
    TASK_CHECK(sp_pingpong_compute(s, d, NULL, out) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_compute(s, d, in, NULL) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_compute(s, NULL, in, out) == SP_NOT_OK);

    /* The armed 10-frame fade started from d=2.0; three frames later the
     * original pulse (fed at frame 0 through the aliased array) has not yet
     * returned at delay 2? It returns at frame 2 on the L tap regardless of
     * the blend weight at frame 2 (fade weight 3/10): both old (2.0) and new
     * (2.0, because the legal change kept 2.0) taps are identical. */
    {
        int i;
        for (i = 0; i < 4; ++i) {
            alias[0] = (i == 0) ? 1.0f : 0.0f;
            alias[1] = 0.0f;
            TASK_CHECK(sp_pingpong_compute(s, d, alias, alias) == SP_OK);
            if (i == 2) {
                TASK_CHECK(fabs((double)alias[0] - 1.0) < 1.0e-6);
            }
        }
    }

    TASK_CHECK(sp_pingpong_destroy(&d) == SP_OK);
    TASK_CHECK(d == NULL);
    TASK_CHECK(sp_pingpong_destroy(&d) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_destroy(NULL) == SP_NOT_OK);
    TASK_CHECK(sp_destroy(&s) == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Driver-facing case table (task_support/driver.c runs this group)    */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"StereoDelay", "routing_unequal_pulses",   case_routing},
    {"StereoDelay", "fractional_wrap_automation", case_fractional_wrap},
    {"StereoDelay", "transition_queue_double_change", case_transition_queue},
    {"StereoDelay", "inout_same_address",       case_inout_alias},
    {"StereoDelay", "bpm_120_to_103_fractional", case_bpm_tempo_change},
    {"StereoDelay", "lifecycle_validation",     case_lifecycle}
};

const size_t task_case_count =
        sizeof(task_cases) / sizeof(task_cases[0]);
