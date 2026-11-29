////////////////////////////////////////////////////////////////////////////
//                     CLOCK BRIDGE TASK TEST SUITE                       //
//   Independent reference servo, direct convolution against the original //
//   coefficient table, and chunked planar/interleaved streaming checks.  //
////////////////////////////////////////////////////////////////////////////

// task_tests/clock_bridge.c

#include "../task_support/check.h"
#include "clock_bridge.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_TAPS      32
#define TEST_FILTERS   16
#define TEST_FLAGS     (SUBSAMPLE_INTERPOLATE | BLACKMAN_HARRIS)
#define TEST_FS        48000
#define TEST_FD        44100
#define TEST_Q0        ((double) TEST_FS / (double) TEST_FD)
#define TEST_EVENTS    12
#define TEST_FRAMES    1400

// ---- independent reference clock state ----------------------------------

typedef struct {
    double q, target, U;
    uint64_t win_s [CLOCK_BRIDGE_WINDOW_SIZE];
    uint64_t win_p [CLOCK_BRIDGE_WINDOW_SIZE];
    int win_count;
} RefClock;

static void ref_clock_init (RefClock *rc, double q0)
{
    memset (rc, 0, sizeof (*rc));
    rc->q = q0;
    rc->target = q0;
    rc->U = 0.0;
}

// Independent OLS: slope through the means, integer differences first.
static void ref_refit (RefClock *rc, double q0)
{
    int n = rc->win_count, i;

    if (n < 2) {
        rc->target = q0;
        return;
    }

    uint64_t bp = rc->win_p [0], bs = rc->win_s [0];
    double sx = 0.0, sy = 0.0;

    for (i = 0; i < n; ++i) {
        sx += (double) (rc->win_p [i] - bp);
        sy += (double) (rc->win_s [i] - bs);
    }

    double mx = sx / n, my = sy / n, num = 0.0, den = 0.0;

    for (i = 0; i < n; ++i) {
        double x = (double) (rc->win_p [i] - bp) - mx;
        double y = (double) (rc->win_s [i] - bs) - my;
        num += x * y;
        den += x * x;
    }

    double slope = num / den;
    double lo = q0 * 0.998, hi = q0 * 1.002;

    if (slope < lo) slope = lo;
    if (slope > hi) slope = hi;
    rc->target = slope;
}

static void ref_window_push (RefClock *rc, uint64_t s, uint64_t p, double q0)
{
    if (rc->win_count == CLOCK_BRIDGE_WINDOW_SIZE) {
        memmove (rc->win_s, rc->win_s + 1, (CLOCK_BRIDGE_WINDOW_SIZE - 1) * sizeof (uint64_t));
        memmove (rc->win_p, rc->win_p + 1, (CLOCK_BRIDGE_WINDOW_SIZE - 1) * sizeof (uint64_t));
        rc->win_count--;
    }

    rc->win_s [rc->win_count] = s;
    rc->win_p [rc->win_count] = p;
    rc->win_count++;
    ref_refit (rc, q0);
}

// One reference frame: events at this frame first, then the exact servo
// regression and position advance from the specification.
static void ref_frame (RefClock *rc, const ClockBridgeEvent *ev_at_k, int nev,
                       uint64_t frame, double q0)
{
    int i;

    for (i = 0; i < nev; ++i)
        if (ev_at_k [i].k == frame)
            ref_window_push (rc, ev_at_k [i].s, ev_at_k [i].p, q0);

    double delta = (rc->target - rc->q) / 64.0;
    double limit = q0 * 1e-6;

    if (delta < -limit) delta = -limit;
    if (delta > limit) delta = limit;

    rc->q += delta;
    rc->U += rc->q;
}

// ---- independent direct convolution using the original coefficient table -

static double ref_tap_sum (const artsample_t *filter, const double *sig, long base,
                           int taps, int available)
{
    double sum = 0.0;
    int t;

    for (t = 0; t < taps; ++t) {
        long idx = base + t;
        double v = 0.0;

        if (idx >= 0 && idx < available)
            v = sig [idx];

        sum += (double) filter [t] * v;     // plain forward order, independent of apply_filter()
    }

    return sum;
}

// U is the nominal position without the resampler's half-tap startup delay,
// so the FIR center sits at input coordinate U - numTaps/2. The fractional
// phase is unchanged because the delay is an integer.
static double ref_subsample (Resample *r, const double *sig, int available, double U)
{
    double pos = U - r->numTaps / 2.0;
    double scaled = (pos - floor (pos)) * r->numFilters;
    int fi = (int) floor (scaled);
    double frac = scaled - fi;
    long base = (long) floor (pos) - r->numTaps / 2 + 1;

    double a = ref_tap_sum (r->filters [fi], sig, base, r->numTaps, available);
    double b = ref_tap_sum (r->filters [fi + 1], sig, base, r->numTaps, available);

    return a * (1.0 - frac) + b * frac;
}

// ---- event and signal schedules -----------------------------------------

static const double seg_drift [TEST_EVENTS] = {
    0.0, 0.004, 0.004, -0.003, -0.003, 0.009, 0.009, -0.011, -0.011, 0.001, 0.001, 0.0
};

static void build_events (ClockBridgeEvent *ev, double q0, int gap, uint64_t k0)
{
    uint64_t s = (UINT64_C (1) << 60) + 12345;
    uint64_t p = (UINT64_C (1) << 60) + 999;
    uint64_t k = k0;
    int j;

    for (j = 0; j < TEST_EVENTS; ++j) {
        ev [j].k = k;
        ev [j].s = s;
        ev [j].p = p;

        uint64_t dp = (uint64_t) gap * 97 + 13;
        uint64_t ds = (uint64_t) llround ((double) dp * q0 * (1.0 + seg_drift [j]));

        if (ds == 0) ds = 1;

        s += ds;
        p += dp;
        k += gap;
    }
}

static int submit_all_impl (ClockBridge *cb, const ClockBridgeEvent *ev, int n)
{
    int j;

    for (j = 0; j < n; ++j)
        TASK_CHECK (clock_bridge_submit (cb, &ev [j]) == CLOCK_BRIDGE_OK);

    return 0;
}

// propagate a helper failure out of the enclosing (int-returning) case
#define submit_all(cb, ev, n) do { TASK_CHECK (submit_all_impl (cb, ev, n) == 0); } while (0)

static double signal_tone (long m)
{
    return 0.5 * sin (0.0731 * m + 0.3) + 0.35 * sin (0.0217 * m);
}

static double signal_pulse (long m)
{
    return (m == 0 || m == 37 || m == 100 || m == 233) ? 0.8 : 0.0;
}

// Run a bridge one output frame at a time and check every PCM frame against
// the independent convolution and every cursor step against the reference.
static int run_audio_reference (int channels, int signal_kind,
                                const ClockBridgeEvent *ev, int nev)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridge *cb = clock_bridge_create (channels, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
    double lowpass = (double) TEST_FD / ((double) TEST_FS * 1.002);
    Resample *refr = resampleInit (channels, TEST_TAPS, TEST_FILTERS,
                                   lowpass < 1.0 ? lowpass : 1.0, TEST_FLAGS);
    RefClock rc;
    double *sig [8];
    artsample_t *out [8], *out_base [8];
    int ch, j;

    TASK_CHECK (cb != NULL && refr != NULL);
    submit_all (cb, ev, nev);
    ref_clock_init (&rc, TEST_Q0);

    for (ch = 0; ch < channels; ++ch) {
        sig [ch] = calloc (TEST_FRAMES, sizeof (double));
        out_base [ch] = calloc (TEST_FRAMES * 2, sizeof (artsample_t));
        out [ch] = out_base [ch];

        for (j = 0; j < TEST_FRAMES; ++j) {
            double v = signal_kind == 0 ? signal_pulse (j) : signal_tone (j);

            if (channels == 2 && ch == 1)
                v = -v;                              // inverted stereo pair
            else if (channels == 3)
                v = ch == 1 ? signal_pulse (j) : signal_tone (j + 17 * ch);

            sig [ch] [j] = v;
        }
    }

    int fed = 0, produced = 0;
    ClockBridgeStatus st;

    for (;;) {
        ResampleResult res;

        if (fed < TEST_FRAMES) {
            const artsample_t *planes [8];

            for (ch = 0; ch < channels; ++ch)
                planes [ch] = (const artsample_t *) sig [ch] + fed;

            res = clock_bridge_process (cb, planes, TEST_FRAMES - fed, out, 1);
            fed += res.input_used;
        }
        else {
            res = clock_bridge_process (cb, NULL, 0, out, 1);     // history-only drain
        }

        if (!res.output_generated)
            break;

        for (ch = 0; ch < channels; ++ch) {
            double expect = ref_subsample (refr, sig [ch], TEST_FRAMES, rc.U);
            double got = out [ch] [0];

            TASK_CHECK (fabs (got - expect) <= 1e-9);
            out [ch]++;
        }

        ref_frame (&rc, ev, nev, (uint64_t) produced, TEST_Q0);
        produced++;

        TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
        double u = (double) st.position_integer + st.position_fraction;

        TASK_CHECK (fabs (u - rc.U) <= 1e-9);
        TASK_CHECK (st.position_fraction >= 0.0 && st.position_fraction < 1.0);
        TASK_CHECK (fabs (st.q - rc.q) <= 1e-12);
        TASK_CHECK (fabs (st.target - rc.target) <= 1e-12);
        TASK_CHECK (st.window_size == rc.win_count);
        TASK_CHECK (st.output_frames == (uint64_t) produced);
    }

    TASK_CHECK (produced > 100);

    if (channels == 2) {        // inverted pair survives the bridge
        double sumerr = 0.0;
        // re-run not needed: the per-frame check above already covered PCM;
        // verify symmetry directly on a fresh stream
        ClockBridge *cb2 = clock_bridge_create (2, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
        artsample_t *pair = calloc (TEST_FRAMES * 2, sizeof (artsample_t));
        artsample_t *pout = calloc (TEST_FRAMES * 4, sizeof (artsample_t));
        int m;

        for (m = 0; m < TEST_FRAMES; ++m) {
            pair [2 * m] = signal_tone (m);
            pair [2 * m + 1] = -pair [2 * m];
        }

        ResampleResult r = clock_bridge_process_interleaved (cb2, pair, TEST_FRAMES, pout, TEST_FRAMES * 2);
        TASK_CHECK (r.output_generated > 100);

        for (m = 0; m < (int) r.output_generated; ++m)
            sumerr = fmax (sumerr, fabs (pout [2 * m] + pout [2 * m + 1]));

        TASK_CHECK (sumerr <= 1e-12);
        free (pair);
        free (pout);
        clock_bridge_free (cb2);
    }

    for (ch = 0; ch < channels; ++ch) {
        free (sig [ch]);
        free (out_base [ch]);
    }

    resampleFree (refr);
    clock_bridge_free (cb);
    return 0;
}

// ---- clock group ---------------------------------------------------------

static int case_create_rejects (void)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridgeFilterConfig bad_taps = { 30, TEST_FILTERS, TEST_FLAGS };
    ClockBridgeFilterConfig bad_filters = { TEST_TAPS, 0, TEST_FLAGS };

    TASK_CHECK (clock_bridge_create (0, TEST_FS, TEST_FD, &cfg, 16) == NULL);
    TASK_CHECK (clock_bridge_create (9, TEST_FS, TEST_FD, &cfg, 16) == NULL);
    TASK_CHECK (clock_bridge_create (2, 7999, TEST_FD, &cfg, 16) == NULL);
    TASK_CHECK (clock_bridge_create (2, TEST_FS, 192001, &cfg, 16) == NULL);
    TASK_CHECK (clock_bridge_create (2, 8000, 33000, &cfg, 16) == NULL);   // 0.242 < 0.25
    TASK_CHECK (clock_bridge_create (2, 192000, 47999, &cfg, 16) == NULL); // > 4
    TASK_CHECK (clock_bridge_create (2, 8000, 32000, &cfg, 16) != NULL);   // exactly 0.25
    TASK_CHECK (clock_bridge_create (2, 192000, 48000, &cfg, 16) != NULL); // exactly 4
    TASK_CHECK (clock_bridge_create (2, TEST_FS, TEST_FD, &cfg, 0) == NULL);
    TASK_CHECK (clock_bridge_create (2, TEST_FS, TEST_FD, &cfg, 65) == NULL);
    TASK_CHECK (clock_bridge_create (2, TEST_FS, TEST_FD, NULL, 16) == NULL);
    TASK_CHECK (clock_bridge_create (2, TEST_FS, TEST_FD, &bad_taps, 16) == NULL);
    TASK_CHECK (clock_bridge_create (2, TEST_FS, TEST_FD, &bad_filters, 16) == NULL);

    ClockBridgeStatus st;
    TASK_CHECK (clock_bridge_query (NULL, &st) == CLOCK_BRIDGE_ERROR_ARGUMENT);
    return 0;
}

static int case_window_and_2p60 (void)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridge *cb = clock_bridge_create (1, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
    ClockBridgeEvent ev [TEST_EVENTS];
    RefClock rc;
    ClockBridgeStatus st;
    double *in = calloc (TEST_FRAMES, sizeof (double));
    artsample_t *out = calloc (TEST_FRAMES * 2, sizeof (artsample_t));
    int j;

    TASK_CHECK (cb != NULL);
    build_events (ev, TEST_Q0, 64, 0);
    TASK_CHECK (ev [0].s >> 60 == 1 && ev [0].p >> 60 == 1);
    submit_all (cb, ev, TEST_EVENTS);
    ref_clock_init (&rc, TEST_Q0);

    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (st.output_frames == 0 && st.position_integer == 0);
    TASK_CHECK (st.position_fraction == 0.0 && st.window_size == 0);
    TASK_CHECK (st.pending_events == TEST_EVENTS);
    TASK_CHECK (fabs (st.q - TEST_Q0) <= 1e-15 && fabs (st.target - TEST_Q0) <= 1e-15);

    int fed = 0, produced = 0;

    while (produced < (int) ev [TEST_EVENTS - 1].k + 80) {
        const artsample_t *plane = (const artsample_t *) in + fed;
        ResampleResult res = clock_bridge_process (cb, &plane,
                                                   TEST_FRAMES - fed, &out, 1);
        fed += res.input_used;
        TASK_CHECK (res.output_generated == 1);

        ref_frame (&rc, ev, TEST_EVENTS, (uint64_t) produced, TEST_Q0);
        produced++;

        TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
        TASK_CHECK (fabs ((double) st.position_integer + st.position_fraction - rc.U) <= 1e-9);
        TASK_CHECK (fabs (st.q - rc.q) <= 1e-12);
        TASK_CHECK (fabs (st.target - rc.target) <= 1e-12);
        TASK_CHECK (st.window_size == rc.win_count);
    }

    // eight-pair window cap means the oldest two observations were evicted
    TASK_CHECK (st.window_size == CLOCK_BRIDGE_WINDOW_SIZE);
    TASK_CHECK (st.pending_events == 0);

    // the eviction reselected an integer base: target still matches a fresh fit
    // over exactly the last eight pairs
    RefClock check;
    ref_clock_init (&check, TEST_Q0);

    for (j = TEST_EVENTS - CLOCK_BRIDGE_WINDOW_SIZE; j < TEST_EVENTS; ++j)
        ref_window_push (&check, ev [j].s, ev [j].p, TEST_Q0);

    TASK_CHECK (fabs (st.target - check.target) <= 1e-12);

    free (in);
    free (out);
    clock_bridge_free (cb);
    return 0;
}

static int case_drift_clamp (void)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridgeEvent ev [4];
    ClockBridgeStatus st;
    int j;

    // positive drift beyond +0.2% clamps high, negative beyond clamps low
    double drifts [4] = { 0.0, 0.01, 0.01, 0.01 };

    for (j = 0; j < 4; ++j) {
        uint64_t dp = 5000;
        uint64_t ds = (uint64_t) llround ((double) dp * TEST_Q0 * (1.0 + drifts [j]));
        ev [j].k = (uint64_t) (j * 40);
        ev [j].s = (UINT64_C (1) << 60) + 777 + (uint64_t) j * ds;
        ev [j].p = (UINT64_C (1) << 60) + 11 + (uint64_t) j * dp;
    }

    ClockBridge *cb = clock_bridge_create (1, TEST_FS, TEST_FD, &cfg, 16);
    double *in = calloc (400, sizeof (double));
    artsample_t *out = calloc (800, sizeof (artsample_t));
    TASK_CHECK (cb != NULL);
    submit_all (cb, ev, 4);

    int fed = 0, produced = 0;
    const artsample_t *src;
    artsample_t *dst;

    src = in; dst = out;

    while (fed < 400) {
        ResampleResult res = clock_bridge_process (cb, &src,
                                                   400 - fed, &dst, 40);
        fed += res.input_used;
        src += res.input_used;
        dst += res.output_generated;
        produced += res.output_generated;
        if (!res.output_generated) break;
    }

    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (fabs (st.target - TEST_Q0 * 1.002) <= 1e-12);
    TASK_CHECK (st.output_frames == (uint64_t) produced);
    clock_bridge_free (cb);

    cb = clock_bridge_create (1, TEST_FS, TEST_FD, &cfg, 16);
    TASK_CHECK (cb != NULL);

    for (j = 0; j < 4; ++j) {
        uint64_t dp = 5000;
        uint64_t ds = (uint64_t) llround ((double) dp * TEST_Q0 * 0.99);
        ev [j].s = (UINT64_C (1) << 60) + 777 + (uint64_t) j * ds;
        ev [j].p = (UINT64_C (1) << 60) + 11 + (uint64_t) j * dp;
        ev [j].k = (uint64_t) (j * 40);
    }

    submit_all (cb, ev, 4);
    fed = 0;
    src = in; dst = out;

    while (fed < 400) {
        ResampleResult res = clock_bridge_process (cb, &src,
                                                   400 - fed, &dst, 40);
        fed += res.input_used;
        src += res.input_used;
        dst += res.output_generated;
        if (!res.output_generated) break;
    }

    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (fabs (st.target - TEST_Q0 * 0.998) <= 1e-12);

    // mild in-band drift is tracked, not clamped. Large counter intervals keep
    // the integer quantization of ds below the 1e-9 slope tolerance (and each
    // step stays well under the 2^32 jump limit).
    ClockBridge *cb2 = clock_bridge_create (1, TEST_FS, TEST_FD, &cfg, 16);
    TASK_CHECK (cb2 != NULL);
    const uint64_t mild_dp = 1000000000ULL;

    for (j = 0; j < 4; ++j) {
        uint64_t ds = (uint64_t) llround ((double) mild_dp * TEST_Q0 * 1.0007);
        ev [j].s = (UINT64_C (1) << 60) + 777 + (uint64_t) j * ds;
        ev [j].p = (UINT64_C (1) << 60) + 11 + (uint64_t) j * mild_dp;
        ev [j].k = (uint64_t) (j * 40);
    }

    submit_all (cb2, ev, 4);
    fed = 0;
    src = in; dst = out;

    while (fed < 400) {
        ResampleResult res = clock_bridge_process (cb2, &src,
                                                   400 - fed, &dst, 40);
        fed += res.input_used;
        src += res.input_used;
        dst += res.output_generated;
        if (!res.output_generated) break;
    }

    TASK_CHECK (clock_bridge_query (cb2, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (st.target > TEST_Q0 * 0.998 && st.target < TEST_Q0 * 1.002);
    TASK_CHECK (fabs (st.target - TEST_Q0 * 1.0007) <= 1e-9);

    free (in);
    free (out);
    clock_bridge_free (cb);
    clock_bridge_free (cb2);
    return 0;
}

static int case_submit_at_current_frame (void)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridge *cb = clock_bridge_create (1, TEST_FS, TEST_FD, &cfg, 16);
    ClockBridgeStatus st;
    double *in = calloc (300, sizeof (double));
    artsample_t *out = calloc (600, sizeof (artsample_t));
    int fed = 0, produced = 0;
    ResampleResult res;
    const artsample_t *src = in;
    artsample_t *dst = out;

    TASK_CHECK (cb != NULL);

    while (produced < 50) {
        res = clock_bridge_process (cb, &src, 300 - fed, &dst, 1);
        fed += res.input_used;
        src += res.input_used;
        dst += res.output_generated;
        TASK_CHECK (res.output_generated == 1);
        produced++;
    }

    // submitted while frame 50 has not been produced yet: legal, fires next
    ClockBridgeEvent ev = {
        50,
        (UINT64_C (1) << 60) + 500,
        (UINT64_C (1) << 60) + 10
    };
    TASK_CHECK (clock_bridge_submit (cb, &ev) == CLOCK_BRIDGE_OK);
    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (st.pending_events == 1 && st.window_size == 0);

    res = clock_bridge_process (cb, &src, 300 - fed, &dst, 1);
    fed += res.input_used;
    TASK_CHECK (res.output_generated == 1);

    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (st.window_size == 1);          // event applied on frame 50
    TASK_CHECK (st.pending_events == 0);
    TASK_CHECK (fabs (st.target - TEST_Q0) <= 1e-15);   // single pair: nominal target

    free (in);
    free (out);
    clock_bridge_free (cb);
    return 0;
}

static int case_rejections_keep_state (void)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridge *cb = clock_bridge_create (1, TEST_FS, TEST_FD, &cfg, 4);
    ClockBridgeEvent good [4] = {
        { 10, (UINT64_C (1) << 60) + 100, (UINT64_C (1) << 60) + 10 },
        { 20, (UINT64_C (1) << 60) + 200, (UINT64_C (1) << 60) + 20 },
        { 30, (UINT64_C (1) << 60) + 300, (UINT64_C (1) << 60) + 30 },
        { 40, (UINT64_C (1) << 60) + 400, (UINT64_C (1) << 60) + 40 }
    };
    ClockBridgeStatus before, after;
    int j;

    TASK_CHECK (cb != NULL);
    submit_all (cb, good, 4);

    ClockBridgeEvent extra = { 50, (UINT64_C (1) << 60) + 500, (UINT64_C (1) << 60) + 50 };
    TASK_CHECK (clock_bridge_submit (cb, &extra) == CLOCK_BRIDGE_ERROR_CAPACITY);

    TASK_CHECK (clock_bridge_query (cb, &before) == CLOCK_BRIDGE_OK);

    ClockBridgeEvent bad_k = { 15, (UINT64_C (1) << 60) + 450, (UINT64_C (1) << 60) + 45 };
    TASK_CHECK (clock_bridge_submit (cb, &bad_k) == CLOCK_BRIDGE_ERROR_K);     // k out of order

    ClockBridgeEvent bad_s = { 50, (UINT64_C (1) << 60) + 350, (UINT64_C (1) << 60) + 50 };
    TASK_CHECK (clock_bridge_submit (cb, &bad_s) == CLOCK_BRIDGE_ERROR_COUNTER);

    ClockBridgeEvent big_jump = { 50, good [3].s + ((uint64_t) 1 << 32) + 1,
                                  (UINT64_C (1) << 60) + 50 };
    TASK_CHECK (clock_bridge_submit (cb, &big_jump) == CLOCK_BRIDGE_ERROR_COUNTER);

    TASK_CHECK (clock_bridge_submit (NULL, &extra) == CLOCK_BRIDGE_ERROR_ARGUMENT);
    TASK_CHECK (clock_bridge_submit (cb, NULL) == CLOCK_BRIDGE_ERROR_ARGUMENT);

    TASK_CHECK (clock_bridge_query (cb, &after) == CLOCK_BRIDGE_OK);
    TASK_CHECK (memcmp (&before, &after, sizeof (after)) == 0);

    // exactly 2^32 is legal; 2^32 + 1 was rejected above
    ClockBridgeFilterConfig cfg2 = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridge *cb2 = clock_bridge_create (1, TEST_FS, TEST_FD, &cfg2, 16);
    ClockBridgeEvent e0 = { 0, (UINT64_C (1) << 60), (UINT64_C (1) << 60) };
    ClockBridgeEvent e1 = { 5, e0.s + ((uint64_t) 1 << 32), e0.p + ((uint64_t) 1 << 32) };
    TASK_CHECK (cb2 != NULL);
    TASK_CHECK (clock_bridge_submit (cb2, &e0) == CLOCK_BRIDGE_OK);
    TASK_CHECK (clock_bridge_submit (cb2, &e1) == CLOCK_BRIDGE_OK);
    clock_bridge_free (cb2);

    // processing after the rejections still follows the independent reference
    ClockBridgeEvent ev [TEST_EVENTS];
    build_events (ev, TEST_Q0, 64, 0);

    // fresh bridge for the reference run (counter memory is per-bridge)
    ClockBridge *cb3 = clock_bridge_create (1, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
    RefClock rc;
    double *in = calloc (TEST_FRAMES, sizeof (double));
    artsample_t *out = calloc (TEST_FRAMES * 2, sizeof (artsample_t));
    ClockBridgeStatus st;
    int fed = 0, produced = 0;
    const artsample_t *src = in;
    artsample_t *dst = out;

    TASK_CHECK (cb3 != NULL);
    submit_all (cb3, ev, TEST_EVENTS);
    ref_clock_init (&rc, TEST_Q0);

    for (j = 0; j < 300; ++j) {
        ResampleResult res = clock_bridge_process (cb3, &src,
                                                   TEST_FRAMES - fed, &dst, 1);
        fed += res.input_used;
        src += res.input_used;
        dst += res.output_generated;
        TASK_CHECK (res.output_generated == 1);
        ref_frame (&rc, ev, TEST_EVENTS, (uint64_t) produced, TEST_Q0);
        produced++;

        TASK_CHECK (clock_bridge_query (cb3, &st) == CLOCK_BRIDGE_OK);
        TASK_CHECK (fabs ((double) st.position_integer + st.position_fraction - rc.U) <= 1e-9);
        TASK_CHECK (fabs (st.q - rc.q) <= 1e-12);
    }

    free (in);
    free (out);
    clock_bridge_free (cb);
    clock_bridge_free (cb3);
    return 0;
}

static int case_query_and_reset (void)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridge *cb = clock_bridge_create (2, TEST_FS, TEST_FD, &cfg, 16);
    ClockBridgeEvent ev [3] = {
        { 0, (UINT64_C (1) << 60) + 1, (UINT64_C (1) << 60) + 2 },
        { 24, (UINT64_C (1) << 60) + 30, (UINT64_C (1) << 60) + 28 },
        { 48, (UINT64_C (1) << 60) + 60, (UINT64_C (1) << 60) + 54 }
    };
    ClockBridgeStatus a, b;
    double *planes [2];
    artsample_t *o [2];
    int ch, m;

    TASK_CHECK (cb != NULL);
    submit_all (cb, ev, 3);

    for (ch = 0; ch < 2; ++ch) {
        planes [ch] = calloc (200, sizeof (double));
        o [ch] = calloc (400, sizeof (artsample_t));

        for (m = 0; m < 200; ++m)
            planes [ch] [m] = signal_tone (m + ch);
    }

    ResampleResult r = clock_bridge_process (cb, (const artsample_t *const *) planes, 200, o, 60);
    TASK_CHECK (r.output_generated == 60);

    TASK_CHECK (clock_bridge_query (cb, &a) == CLOCK_BRIDGE_OK);
    TASK_CHECK (clock_bridge_query (cb, &b) == CLOCK_BRIDGE_OK);
    TASK_CHECK (memcmp (&a, &b, sizeof (a)) == 0);     // repeated query is stable

    clock_bridge_reset (cb);
    TASK_CHECK (clock_bridge_query (cb, &b) == CLOCK_BRIDGE_OK);
    TASK_CHECK (b.output_frames == 0 && b.position_integer == 0 && b.position_fraction == 0.0);
    TASK_CHECK (b.window_size == 0 && b.pending_events == 0);
    TASK_CHECK (fabs (b.q - TEST_Q0) <= 1e-15 && fabs (b.target - TEST_Q0) <= 1e-15);

    // reuse after reset matches a freshly created bridge bit-for-bit
    ClockBridge *fresh = clock_bridge_create (2, TEST_FS, TEST_FD, &cfg, 16);
    artsample_t *o2 [2];
    TASK_CHECK (fresh != NULL);
    submit_all (cb, ev, 3);
    submit_all (fresh, ev, 3);

    for (ch = 0; ch < 2; ++ch)
        o2 [ch] = calloc (400, sizeof (artsample_t));

    ResampleResult r1 = clock_bridge_process (cb, (const artsample_t *const *) planes, 200, o, 60);
    ResampleResult r2 = clock_bridge_process (fresh, (const artsample_t *const *) planes, 200, o2, 60);
    TASK_CHECK (r1.output_generated == r2.output_generated && r1.input_used == r2.input_used);

    for (ch = 0; ch < 2; ++ch)
        for (m = 0; m < (int) r1.output_generated; ++m)
            TASK_CHECK (o [ch] [m] == o2 [ch] [m]);

    for (ch = 0; ch < 2; ++ch) {
        free (planes [ch]);
        free (o [ch]);
        free (o2 [ch]);
    }

    clock_bridge_free (cb);
    clock_bridge_free (fresh);
    return 0;
}

// ---- audio group ---------------------------------------------------------

static int case_audio_pulse (void)
{
    ClockBridgeEvent ev [TEST_EVENTS];
    build_events (ev, TEST_Q0, 64, 0);
    return run_audio_reference (1, 0, ev, TEST_EVENTS);
}

static int case_audio_dual_tone (void)
{
    ClockBridgeEvent ev [TEST_EVENTS];
    build_events (ev, TEST_Q0, 57, 8);     // events straddle servo target switches
    return run_audio_reference (1, 1, ev, TEST_EVENTS);
}

static int case_audio_inverted_stereo (void)
{
    ClockBridgeEvent ev [TEST_EVENTS];
    build_events (ev, TEST_Q0, 71, 0);
    return run_audio_reference (2, 1, ev, TEST_EVENTS);
}

// ---- streaming group -----------------------------------------------------

typedef struct {
    double *planar [3];
    artsample_t *interleaved;
    int frames;
} StreamInput;

static void make_stream_input (StreamInput *si, int frames)
{
    int ch, m;
    si->frames = frames;
    si->interleaved = calloc ((size_t) frames * 3, sizeof (artsample_t));

    for (ch = 0; ch < 3; ++ch)
        si->planar [ch] = calloc (frames, sizeof (double));

    for (m = 0; m < frames; ++m) {
        double v0 = signal_tone (m);
        double v1 = signal_pulse (m);
        double v2 = 0.6 * sin (0.0443 * m + 1.7) + 0.25 * sin (0.0129 * m);

        si->planar [0] [m] = v0;
        si->planar [1] [m] = v1;
        si->planar [2] [m] = v2;
        si->interleaved [3 * m] = v0;
        si->interleaved [3 * m + 1] = v1;
        si->interleaved [3 * m + 2] = v2;
    }
}

static void free_stream_input (StreamInput *si)
{
    int ch;

    for (ch = 0; ch < 3; ++ch)
        free (si->planar [ch]);

    free (si->interleaved);
}

typedef struct {
    artsample_t *planar [3];
    artsample_t *interleaved;
    int frames;
} StreamOutput;

static StreamOutput *alloc_output (void)
{
    int ch;
    StreamOutput *so = calloc (1, sizeof (StreamOutput));

    for (ch = 0; ch < 3; ++ch)
        so->planar [ch] = calloc (TEST_FRAMES * 2, sizeof (artsample_t));

    so->interleaved = calloc (TEST_FRAMES * 2 * 3, sizeof (artsample_t));
    return so;
}

static void free_output (StreamOutput *so)
{
    int ch;

    for (ch = 0; ch < 3; ++ch)
        free (so->planar [ch]);

    free (so->interleaved);
    free (so);
}

// Drive one complete conversion. in_chunk <= 0 means a single whole-block
// call; out_cap is the per-call output capacity. Drains with NULL input so
// every layout/chunking ends at the same final history state.
static int drive_planar (ClockBridge *cb, const StreamInput *si, StreamOutput *so,
                         int in_chunk, int out_cap)
{
    int fed = 0, total = 0;

    if (in_chunk <= 0) {
        int ch;

        ResampleResult r = clock_bridge_process (cb, (const artsample_t *const *) si->planar,
                                                 si->frames, so->planar, si->frames * 2);
        fed = r.input_used;
        total = r.output_generated;

        // advance to the tail so the history-only drain appends instead of overwriting
        for (ch = 0; ch < 3; ++ch)
            so->planar [ch] += total;
    }
    else {
        while (fed < si->frames) {
            int n = si->frames - fed;
            const artsample_t *planes [3];
            int ch;

            if (n > in_chunk) n = in_chunk;

            for (ch = 0; ch < 3; ++ch)
                planes [ch] = si->planar [ch] + fed;

            ResampleResult r = clock_bridge_process (cb, planes, n, so->planar, out_cap);
            fed += r.input_used;

            for (ch = 0; ch < 3; ++ch)
                so->planar [ch] += r.output_generated;

            total += r.output_generated;
        }
    }

    for (;;) {
        artsample_t *planes [3];
        int ch;

        // write at the current tail; so->planar has advanced with every frame
        for (ch = 0; ch < 3; ++ch)
            planes [ch] = so->planar [ch];

        ResampleResult r = clock_bridge_process (cb, NULL, 0, planes, out_cap);

        if (!r.output_generated)
            break;

        for (ch = 0; ch < 3; ++ch)
            so->planar [ch] += r.output_generated;

        total += r.output_generated;
    }

    // rewind the advanced pointers for callers that want indexed access
    {
        int ch;

        for (ch = 0; ch < 3; ++ch)
            so->planar [ch] -= total;
    }

    so->frames = total;
    return fed;
}

static int drive_interleaved (ClockBridge *cb, const StreamInput *si, StreamOutput *so,
                              int in_chunk, int out_cap)
{
    int fed = 0, total = 0;

    if (in_chunk <= 0) {
        ResampleResult r = clock_bridge_process_interleaved (cb, si->interleaved, si->frames,
                                                             so->interleaved, si->frames * 2);
        fed = r.input_used;
        total = r.output_generated;
    }
    else {
        const artsample_t *src = si->interleaved;
        artsample_t *dst = so->interleaved;

        while (fed < si->frames) {
            int n = si->frames - fed;

            if (n > in_chunk) n = in_chunk;

            ResampleResult r = clock_bridge_process_interleaved (cb, src, n, dst, out_cap);
            fed += r.input_used;
            src += (size_t) r.input_used * 3;
            dst += (size_t) r.output_generated * 3;
            total += r.output_generated;
        }
    }

    for (;;) {
        artsample_t *dst = so->interleaved + (size_t) total * 3;
        ResampleResult r = clock_bridge_process_interleaved (cb, NULL, 0, dst, out_cap);

        if (!r.output_generated)
            break;

        total += r.output_generated;
    }

    so->frames = total;
    return fed;
}

static int compare_outputs_impl (const StreamOutput *a, const StreamOutput *b, int interleaved_too)
{
    int ch, m;

    TASK_CHECK (a->frames == b->frames && a->frames > 100);

    for (ch = 0; ch < 3; ++ch)
        for (m = 0; m < a->frames; ++m)
            TASK_CHECK (fabs ((double) a->planar [ch] [m] - b->planar [ch] [m]) <= 1e-9);

    if (interleaved_too) {
        for (m = 0; m < a->frames * 3; ++m)
            TASK_CHECK (fabs ((double) a->interleaved [m] - b->interleaved [m]) <= 1e-9);

        // the two layouts share one frame clock: sample-for-sample equality
        for (ch = 0; ch < 3; ++ch)
            for (m = 0; m < a->frames; ++m)
                TASK_CHECK (fabs ((double) a->planar [ch] [m] - b->interleaved [3 * m + ch]) <= 1e-9);
    }

    return 0;
}

#define compare_outputs(a, b, t) do { TASK_CHECK (compare_outputs_impl (a, b, t) == 0); } while (0)

// One output was produced planar and the other interleaved from the same
// schedule; they share one frame clock, so the samples must match per channel.
static int compare_cross_layout_impl (const StreamOutput *planar, const StreamOutput *interleaved)
{
    int ch, m;

    TASK_CHECK (planar->frames == interleaved->frames && planar->frames > 100);

    for (ch = 0; ch < 3; ++ch)
        for (m = 0; m < planar->frames; ++m)
            TASK_CHECK (fabs ((double) planar->planar [ch] [m] -
                              interleaved->interleaved [3 * m + ch]) <= 1e-9);

    return 0;
}

#define compare_cross_layout(p, i) do { TASK_CHECK (compare_cross_layout_impl (p, i) == 0); } while (0)

static int case_stream_planar_chunks (void)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridgeEvent ev [TEST_EVENTS];
    StreamInput si;
    int chunks [3] = { 1, 7, 113 };
    int caps [2] = { 1, 17 };
    int i, j;

    build_events (ev, TEST_Q0, 64, 0);
    make_stream_input (&si, TEST_FRAMES);

    ClockBridge *cb0 = clock_bridge_create (3, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
    StreamOutput *whole = alloc_output ();
    TASK_CHECK (cb0 != NULL);
    submit_all (cb0, ev, TEST_EVENTS);
    TASK_CHECK (drive_planar (cb0, &si, whole, 0, si.frames * 2) == si.frames);

    for (i = 0; i < 3; ++i)
        for (j = 0; j < 2; ++j) {
            ClockBridge *cb = clock_bridge_create (3, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
            StreamOutput *part = alloc_output ();
            TASK_CHECK (cb != NULL);
            submit_all (cb, ev, TEST_EVENTS);
            TASK_CHECK (drive_planar (cb, &si, part, chunks [i], caps [j]) == si.frames);
            compare_outputs (whole, part, 0);
            free_output (part);
            clock_bridge_free (cb);
        }

    free_output (whole);
    free_stream_input (&si);
    clock_bridge_free (cb0);
    return 0;
}

static int case_stream_interleaved_chunks (void)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridgeEvent ev [TEST_EVENTS];
    StreamInput si;
    int chunks [3] = { 1, 7, 113 };
    int caps [2] = { 1, 17 };
    int i, j;

    build_events (ev, TEST_Q0, 64, 0);
    make_stream_input (&si, TEST_FRAMES);

    ClockBridge *cb0 = clock_bridge_create (3, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
    StreamOutput *whole = alloc_output ();
    TASK_CHECK (cb0 != NULL);
    submit_all (cb0, ev, TEST_EVENTS);
    TASK_CHECK (drive_interleaved (cb0, &si, whole, 0, si.frames * 2) == si.frames);

    for (i = 0; i < 3; ++i)
        for (j = 0; j < 2; ++j) {
            ClockBridge *cb = clock_bridge_create (3, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
            StreamOutput *part = alloc_output ();
            TASK_CHECK (cb != NULL);
            submit_all (cb, ev, TEST_EVENTS);
            TASK_CHECK (drive_interleaved (cb, &si, part, chunks [i], caps [j]) == si.frames);
            TASK_CHECK (part->frames == whole->frames);

            int m;

            for (m = 0; m < whole->frames * 3; ++m)
                TASK_CHECK (fabs ((double) whole->interleaved [m] - part->interleaved [m]) <= 1e-9);

            free_output (part);
            clock_bridge_free (cb);
        }

    // planar whole-block versus interleaved whole-block share the same clock
    ClockBridge *cbp = clock_bridge_create (3, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
    StreamOutput *planar = alloc_output ();
    TASK_CHECK (cbp != NULL);
    submit_all (cbp, ev, TEST_EVENTS);
    TASK_CHECK (drive_planar (cbp, &si, planar, 0, si.frames * 2) == si.frames);
    compare_cross_layout (planar, whole);

    free_output (planar);
    free_output (whole);
    free_stream_input (&si);
    clock_bridge_free (cbp);
    clock_bridge_free (cb0);
    return 0;
}

static int case_capacity_history_reset (void)
{
    ClockBridgeFilterConfig cfg = { TEST_TAPS, TEST_FILTERS, TEST_FLAGS };
    ClockBridge *cb = clock_bridge_create (3, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
    ClockBridgeEvent ev [TEST_EVENTS];
    ClockBridgeStatus st;
    StreamInput si;
    int ch;

    TASK_CHECK (cb != NULL);
    build_events (ev, TEST_Q0, 64, 0);

    // zero output capacity: nothing moves, in particular no event is applied
    submit_all (cb, ev, TEST_EVENTS);
    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (st.pending_events == TEST_EVENTS && st.output_frames == 0);

    make_stream_input (&si, 200);
    artsample_t *sink = calloc (128 * 3, sizeof (artsample_t));
    artsample_t *planes [3];

    for (ch = 0; ch < 3; ++ch)
        planes [ch] = calloc (128, sizeof (artsample_t));

    ResampleResult rz = clock_bridge_process (cb, (const artsample_t *const *) si.planar,
                                              200, planes, 0);
    TASK_CHECK (rz.input_used == 0 && rz.output_generated == 0);
    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (st.pending_events == TEST_EVENTS && st.output_frames == 0);

    ResampleResult rzi = clock_bridge_process_interleaved (cb, si.interleaved, 200, sink, 0);
    TASK_CHECK (rzi.input_used == 0 && rzi.output_generated == 0);

    // insufficient history with no input: no output and the frame-0 event stays queued
    ResampleResult rn = clock_bridge_process (cb, NULL, 0, planes, 8);
    TASK_CHECK (rn.input_used == 0 && rn.output_generated == 0);
    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (st.pending_events == TEST_EVENTS && st.window_size == 0);

    // The startup history is prefilled with numTaps zero samples, so the very
    // first output frame needs exactly one real input frame (not half_taps).
    ResampleResult r1 = clock_bridge_process (cb, (const artsample_t *const *) si.planar,
                                              200, planes, 1);
    TASK_CHECK (r1.output_generated == 1 && r1.input_used == 1);
    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (st.window_size == 1 && st.pending_events == TEST_EVENTS - 1);

    // History-only production needs an upsampling bridge: limit a call by its
    // output capacity while input remains, leaving a real sample inside the
    // lookahead window, then produce further frames with no input at all.
    ClockBridge *up = clock_bridge_create (3, TEST_FD, TEST_FS, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
    ClockBridgeEvent up_ev [3] = {
        { 0, (UINT64_C (1) << 60) + 1, (UINT64_C (1) << 60) + 2 },
        { 30, (UINT64_C (1) << 60) + 40, (UINT64_C (1) << 60) + 36 },
        { 60, (UINT64_C (1) << 60) + 80, (UINT64_C (1) << 60) + 70 }
    };
    TASK_CHECK (up != NULL);
    submit_all (up, up_ev, 3);

    artsample_t *up_base [3], *up_planes [3];

    for (ch = 0; ch < 3; ++ch) {
        up_base [ch] = calloc (128, sizeof (artsample_t));
        up_planes [ch] = up_base [ch];
    }

    ResampleResult u1 = clock_bridge_process (up, (const artsample_t *const *) si.planar,
                                              200, up_planes, 1);
    TASK_CHECK (u1.output_generated == 1);

    for (ch = 0; ch < 3; ++ch)
        up_planes [ch] += u1.output_generated;

    int drained = 0;

    for (;;) {
        ResampleResult r = clock_bridge_process (up, NULL, 0, up_planes, 1);

        if (!r.output_generated)
            break;

        for (ch = 0; ch < 3; ++ch)
            up_planes [ch] += r.output_generated;

        drained += r.output_generated;
        TASK_CHECK (drained < 128);
    }

    TASK_CHECK (drained > 0);

    for (ch = 0; ch < 3; ++ch)
        free (up_base [ch]);

    clock_bridge_free (up);

    // reset clears everything; a reused bridge then matches a fresh one
    clock_bridge_reset (cb);
    TASK_CHECK (clock_bridge_query (cb, &st) == CLOCK_BRIDGE_OK);
    TASK_CHECK (st.output_frames == 0 && st.position_integer == 0 && st.position_fraction == 0.0);
    TASK_CHECK (st.q == TEST_Q0 && st.target == TEST_Q0);
    TASK_CHECK (st.window_size == 0 && st.pending_events == 0);

    ClockBridge *fresh = clock_bridge_create (3, TEST_FS, TEST_FD, &cfg, CLOCK_BRIDGE_MAX_EVENTS);
    StreamOutput *a = alloc_output (), *b = alloc_output ();
    TASK_CHECK (fresh != NULL);
    submit_all (cb, ev, TEST_EVENTS);
    submit_all (fresh, ev, TEST_EVENTS);
    TASK_CHECK (drive_planar (cb, &si, a, 113, 17) == 200);
    TASK_CHECK (drive_planar (fresh, &si, b, 113, 17) == 200);
    compare_outputs (a, b, 0);

    free_output (a);
    free_output (b);
    free_stream_input (&si);
    for (ch = 0; ch < 3; ++ch)
        free (planes [ch]);
    free (sink);
    clock_bridge_free (fresh);
    clock_bridge_free (cb);
    return 0;
}

// ---- registry ------------------------------------------------------------

const struct task_case task_cases [] = {
    { "clock",     "create_rejects",        case_create_rejects },
    { "clock",     "window_and_2p60",       case_window_and_2p60 },
    { "clock",     "drift_clamp",           case_drift_clamp },
    { "clock",     "submit_at_current_frame", case_submit_at_current_frame },
    { "clock",     "rejections_keep_state", case_rejections_keep_state },
    { "clock",     "query_and_reset",       case_query_and_reset },
    { "audio",     "pulse_convolution",     case_audio_pulse },
    { "audio",     "dual_tone_convolution", case_audio_dual_tone },
    { "audio",     "inverted_stereo",       case_audio_inverted_stereo },
    { "streaming", "planar_chunks",         case_stream_planar_chunks },
    { "streaming", "interleaved_chunks",    case_stream_interleaved_chunks },
    { "streaming", "capacity_history_reset", case_capacity_history_reset }
};

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases [0]);
