////////////////////////////////////////////////////////////////////////////
//                       CLOCK BRIDGE (servo ASRC)                        //
//   Clock-tracking wrapper around the sinc resampler. The capture and    //
//   playback devices run independent sample clocks; hardware frame       //
//   counter observations drive a bounded servo that continuously trims   //
//   the per-output-frame source position while the original FIR loop     //
//   does the actual audio convolution.                                   //
////////////////////////////////////////////////////////////////////////////

// clock_bridge.h

#ifndef CLOCK_BRIDGE_H
#define CLOCK_BRIDGE_H

#include "resampler.h"

#ifdef __cplusplus
extern "C" {
#endif

// Return codes. Any rejected submission leaves the event queue, estimation
// window and all audio state untouched.

enum {
    CLOCK_BRIDGE_OK = 0,
    CLOCK_BRIDGE_ERROR_ARGUMENT = -1,     // NULL/invalid argument
    CLOCK_BRIDGE_ERROR_CAPACITY = -2,     // pending event queue is full
    CLOCK_BRIDGE_ERROR_K = -3,            // k behind output or not strictly increasing
    CLOCK_BRIDGE_ERROR_COUNTER = -4       // s/p not strictly increasing, or jump > 2^32
};

#define CLOCK_BRIDGE_MAX_EVENTS   64      // hard cap on pending events
#define CLOCK_BRIDGE_WINDOW_SIZE  8       // max observations used for the OLS fit

// Filter configuration used to build the underlying resampler. The lowpass
// ratio is fixed at creation to min(1, Fd / (Fs * 1.002)) and the coefficient
// table is never rebuilt.

typedef struct {
    int num_taps;                         // 4 - 1024, multiple of 4
    int num_filters;                      // 1 - 1024
    int flags;                            // resampler flags, e.g. SUBSAMPLE_INTERPOLATE | BLACKMAN_HARRIS
} ClockBridgeFilterConfig;

// A single hardware observation. k is the absolute output frame number
// (counted from creation) before which the event must take effect. s and p
// are the capture and playback hardware cumulative frame counters read at
// the same instant.

typedef struct {
    uint64_t k;
    uint64_t s;
    uint64_t p;
} ClockBridgeEvent;

// Snapshot of the servo state. position_integer / position_fraction split
// the nominal source position U; the fraction is in [0,1). The large integer
// part is never folded into a floating-point absolute position.

typedef struct {
    uint64_t output_frames;               // frames actually produced so far
    uint64_t position_integer;            // floor(U_k)
    double position_fraction;             // U_k - floor(U_k), in [0,1)
    double q;                             // current source frames per output frame
    double target;                        // current servo target T
    int window_size;                      // observations in the active fit window
    int pending_events;                   // events not yet effective
} ClockBridgeStatus;

typedef struct ClockBridge ClockBridge;

// Create a bridge for num_channels (1-8) between integer nominal rates
// source_rate and dest_rate (8000-192000, ratio within [0.25,4]). event_cap
// is bounded by CLOCK_BRIDGE_MAX_EVENTS. Returns NULL on invalid arguments or
// allocation failure.

ClockBridge *clock_bridge_create (int num_channels, int source_rate, int dest_rate,
                                  const ClockBridgeFilterConfig *config, int event_cap);

// Queue an observation. The event must take effect before frame ev.k is
// generated, may be submitted early, and is rejected (with no state change)
// on any validity error or when the queue is full.

int clock_bridge_submit (ClockBridge *cb, const ClockBridgeEvent *ev);

// Planar and interleaved processing. Both share one frame clock and one servo;
// per-channel histories stay independent inside the resampler. The input may
// be partially consumed. Output may still be produced with no (further) input
// while the stored history is sufficient; zero output capacity or insufficient
// history never applies a pending event.

ResampleResult clock_bridge_process (ClockBridge *cb, const artsample_t *const *input,
                                     int num_input_frames, artsample_t *const *output,
                                     int num_output_frames);

ResampleResult clock_bridge_process_interleaved (ClockBridge *cb, const artsample_t *input,
                                                 int num_input_frames, artsample_t *output,
                                                 int num_output_frames);

// Fill *status with the current servo snapshot. Returns
// CLOCK_BRIDGE_ERROR_ARGUMENT on bad arguments.

int clock_bridge_query (const ClockBridge *cb, ClockBridgeStatus *status);

// Clear all audio history, pending events and the observation window, and
// return the servo to q = Fs/Fd with U = 0 and no output frames.

void clock_bridge_reset (ClockBridge *cb);

// Destroy the bridge and all its storage.

void clock_bridge_free (ClockBridge *cb);

#ifdef __cplusplus
}
#endif

#endif
