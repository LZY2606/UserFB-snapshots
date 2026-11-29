////////////////////////////////////////////////////////////////////////////
//                       CLOCK BRIDGE (servo ASRC)                        //
//   Bounded observation queue, OLS clock estimator and one-pole servo    //
//   wrapped around the unchanged sinc FIR loop in resampler.c.           //
////////////////////////////////////////////////////////////////////////////

// clock_bridge.c

#include "clock_bridge.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>

struct ClockBridge {
    Resample *resampler;

    // nominal geometry
    int num_channels;
    double q0;                            // Fs / Fd
    double servo_limit;                   // q0 * 1e-6
    double slope_lo, slope_hi;            // q0 * 0.998, q0 * 1.002

    // pending events, kept sorted by k (bounded array, capacity <= 64)
    ClockBridgeEvent events [CLOCK_BRIDGE_MAX_EVENTS];
    int event_count;
    int event_cap;

    // validity memory for submitted observations (survives the queue)
    uint64_t last_k, last_s, last_p;
    int have_last;

    // OLS window: absolute integer counters, at most 8 pairs
    uint64_t win_s [CLOCK_BRIDGE_WINDOW_SIZE];
    uint64_t win_p [CLOCK_BRIDGE_WINDOW_SIZE];
    int win_count;

    // servo state
    uint64_t output_frames;               // frames actually produced
    uint64_t pos_integer;                 // floor(U)
    double pos_fraction;                  // U - floor(U), always in [0,1)
    double q;
    double target;

    ResampleFrameHook hook;
};

// ---- OLS estimator -------------------------------------------------------

// Refit s versus p over the current window with an ordinary least squares fit
// including an intercept. All counter differences are taken in the integer
// domain first; only the differences ever become doubles. With fewer than two
// pairs the nominal ratio is used.

static void refit_target (ClockBridge *cb)
{
    int n = cb->win_count, i;

    if (n < 2) {
        cb->target = cb->q0;
        return;
    }

    double sum_x = 0.0, sum_y = 0.0, sum_xy = 0.0, sum_xx = 0.0;
    uint64_t base_p = cb->win_p [0];
    uint64_t base_s = cb->win_s [0];

    for (i = 0; i < n; ++i) {
        double x = (double) (cb->win_p [i] - base_p);
        double y = (double) (cb->win_s [i] - base_s);

        sum_x += x;
        sum_y += y;
        sum_xy += x * y;
        sum_xx += x * x;
    }

    double denom = (double) n * sum_xx - sum_x * sum_x;
    double slope = ((double) n * sum_xy - sum_x * sum_y) / denom;

    if (slope < cb->slope_lo)
        slope = cb->slope_lo;
    else if (slope > cb->slope_hi)
        slope = cb->slope_hi;

    cb->target = slope;
}

// Add an observation that has just become effective. The window holds at most
// the eight most recent pairs; when the oldest pair is dropped the first
// remaining pair becomes the new integer base for the fit.

static void window_push (ClockBridge *cb, uint64_t s, uint64_t p)
{
    if (cb->win_count == CLOCK_BRIDGE_WINDOW_SIZE) {
        memmove (cb->win_s, cb->win_s + 1, (CLOCK_BRIDGE_WINDOW_SIZE - 1) * sizeof (uint64_t));
        memmove (cb->win_p, cb->win_p + 1, (CLOCK_BRIDGE_WINDOW_SIZE - 1) * sizeof (uint64_t));
        cb->win_count--;
    }

    cb->win_s [cb->win_count] = s;
    cb->win_p [cb->win_count] = p;
    cb->win_count++;

    refit_target (cb);
}

// ---- per-frame servo hook ------------------------------------------------

// Called by the resampler immediately before frame output_frames is convolved.
// Only events whose k equals the frame being generated take effect, and this
// runs only for frames that are actually produced.

static void bridge_begin_frame (void *ctx)
{
    ClockBridge *cb = (ClockBridge *) ctx;

    while (cb->event_count && cb->events [0].k == cb->output_frames) {
        ClockBridgeEvent ev = cb->events [0];

        memmove (cb->events, cb->events + 1, (cb->event_count - 1) * sizeof (ClockBridgeEvent));
        cb->event_count--;

        window_push (cb, ev.s, ev.p);
    }
}

// Called after the convolution at U_k. Computes the clamped regression step,
// advances the split integer/fraction nominal position and hands the resampler
// the source-frame step to apply on top of its own startup delay.

static void bridge_end_frame (void *ctx, double *step)
{
    ClockBridge *cb = (ClockBridge *) ctx;
    double delta = (cb->target - cb->q) / 64.0;

    if (delta < -cb->servo_limit)
        delta = -cb->servo_limit;
    else if (delta > cb->servo_limit)
        delta = cb->servo_limit;

    cb->q += delta;

    double advanced = cb->pos_fraction + cb->q;
    double whole = floor (advanced);

    cb->pos_integer += (uint64_t) whole;
    cb->pos_fraction = advanced - whole;

    cb->output_frames++;
    *step = cb->q;
}

// ---- construction / teardown ---------------------------------------------

ClockBridge *clock_bridge_create (int num_channels, int source_rate, int dest_rate,
                                  const ClockBridgeFilterConfig *config, int event_cap)
{
    if (!config || num_channels < 1 || num_channels > 8)
        return NULL;

    if (source_rate < 8000 || source_rate > 192000 || dest_rate < 8000 || dest_rate > 192000)
        return NULL;

    // Fs/Fd must lie in [0.25, 4]; checked with integer arithmetic.
    if (4 * source_rate < dest_rate || source_rate > 4 * dest_rate)
        return NULL;

    if (event_cap < 1 || event_cap > CLOCK_BRIDGE_MAX_EVENTS)
        return NULL;

    if (config->num_taps < 4 || config->num_taps > 1024 || (config->num_taps & 3))
        return NULL;

    if (config->num_filters < 1 || config->num_filters > 1024)
        return NULL;

    ClockBridge *cb = calloc (1, sizeof (ClockBridge));

    if (!cb)
        return NULL;

    cb->num_channels = num_channels;
    cb->event_cap = event_cap;
    cb->q0 = (double) source_rate / (double) dest_rate;
    cb->q = cb->q0;
    cb->target = cb->q0;
    cb->servo_limit = cb->q0 * 1e-6;
    cb->slope_lo = cb->q0 * 0.998;
    cb->slope_hi = cb->q0 * 1.002;

    // The lowpass is fixed at creation and the coefficient table is never rebuilt.
    double lowpass = (double) dest_rate / ((double) source_rate * 1.002);

    if (lowpass > 1.0)
        lowpass = 1.0;

    cb->resampler = resampleInit (num_channels, config->num_taps, config->num_filters,
                                  lowpass, config->flags);

    if (!cb->resampler) {
        free (cb);
        return NULL;
    }

    cb->hook.ctx = cb;
    cb->hook.begin_frame = bridge_begin_frame;
    cb->hook.end_frame = bridge_end_frame;

    return cb;
}

void clock_bridge_free (ClockBridge *cb)
{
    if (cb) {
        resampleFree (cb->resampler);
        free (cb);
    }
}

// ---- observation submission ----------------------------------------------

int clock_bridge_submit (ClockBridge *cb, const ClockBridgeEvent *ev)
{
    if (!cb || !ev)
        return CLOCK_BRIDGE_ERROR_ARGUMENT;

    // Must take effect before a frame that has not been produced yet.
    if (ev->k < cb->output_frames)
        return CLOCK_BRIDGE_ERROR_K;

    // k strictly increasing across every observation ever submitted.
    if (cb->have_last && ev->k <= cb->last_k)
        return CLOCK_BRIDGE_ERROR_K;

    if (cb->have_last) {
        if (ev->s <= cb->last_s || ev->p <= cb->last_p)
            return CLOCK_BRIDGE_ERROR_COUNTER;

        if (ev->s - cb->last_s > ((uint64_t) 1 << 32) ||
            ev->p - cb->last_p > ((uint64_t) 1 << 32))
            return CLOCK_BRIDGE_ERROR_COUNTER;
    }

    if (cb->event_count >= cb->event_cap)
        return CLOCK_BRIDGE_ERROR_CAPACITY;

    // All checks passed: insert keeping the queue sorted on k (validated k's
    // are globally increasing, so this is normally a tail append).
    int slot = cb->event_count;

    while (slot > 0 && cb->events [slot - 1].k > ev->k) {
        cb->events [slot] = cb->events [slot - 1];
        slot--;
    }

    cb->events [slot] = *ev;
    cb->event_count++;

    cb->last_k = ev->k;
    cb->last_s = ev->s;
    cb->last_p = ev->p;
    cb->have_last = 1;

    return CLOCK_BRIDGE_OK;
}

// ---- processing ----------------------------------------------------------

ResampleResult clock_bridge_process (ClockBridge *cb, const artsample_t *const *input,
                                     int num_input_frames, artsample_t *const *output,
                                     int num_output_frames)
{
    ResampleResult empty = { 0, 0 };

    if (!cb)
        return empty;

    if (num_input_frames < 0)
        num_input_frames = 0;

    if (num_output_frames <= 0)
        return empty;       // no capacity: no frame, no event, no servo move

    return resampleProcessServo (cb->resampler, num_input_frames ? input : NULL,
                                 num_input_frames, output, num_output_frames,
                                 cb->q0, &cb->hook);
}

ResampleResult clock_bridge_process_interleaved (ClockBridge *cb, const artsample_t *input,
                                                 int num_input_frames, artsample_t *output,
                                                 int num_output_frames)
{
    ResampleResult empty = { 0, 0 };

    if (!cb)
        return empty;

    if (num_input_frames < 0)
        num_input_frames = 0;

    if (num_output_frames <= 0)
        return empty;

    return resampleProcessServoInterleaved (cb->resampler, num_input_frames ? input : NULL,
                                            num_input_frames, output, num_output_frames,
                                            cb->q0, &cb->hook);
}

// ---- query / reset -------------------------------------------------------

int clock_bridge_query (const ClockBridge *cb, ClockBridgeStatus *status)
{
    if (!cb || !status)
        return CLOCK_BRIDGE_ERROR_ARGUMENT;

    status->output_frames = cb->output_frames;
    status->position_integer = cb->pos_integer;
    status->position_fraction = cb->pos_fraction;
    status->q = cb->q;
    status->target = cb->target;
    status->window_size = cb->win_count;
    status->pending_events = cb->event_count;

    return CLOCK_BRIDGE_OK;
}

void clock_bridge_reset (ClockBridge *cb)
{
    if (!cb)
        return;

    resampleReset (cb->resampler);

    cb->event_count = 0;
    cb->win_count = 0;
    cb->have_last = 0;
    cb->output_frames = 0;
    cb->pos_integer = 0;
    cb->pos_fraction = 0.0;
    cb->q = cb->q0;
    cb->target = cb->q0;
}
