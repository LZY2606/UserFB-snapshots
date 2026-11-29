// Self-contained clock-bridge example: no capture/playback device required.
// The two hardware frame counters are simulated in software with a small,
// slowly changing rate mismatch, then fed to the servo resampler.
//
// Build (64-bit path, matching task_support/run.sh):
//   cc -std=c99 -O2 -DPATH_WIDTH=64 -I. -Itask_src \
//      probes/clock_bridge_example.c resampler.c task_src/clock_bridge.c -lm -o cb_example

#include "clock_bridge.h"
#include <stdio.h>

#define CHANNELS   2
#define FS         48000
#define FD         44100
#define TAPS       32
#define FILTERS    16
#define EVENT_CAP  32
#define BLOCK_IN   97          // arbitrary small input chunks
#define BLOCK_OUT  89          // and small output capacity
#define TOTAL_IN   4096

int main (void)
{
    ClockBridgeFilterConfig cfg = {
        TAPS, FILTERS, SUBSAMPLE_INTERPOLATE | BLACKMAN_HARRIS
    };

    ClockBridge *cb = clock_bridge_create (CHANNELS, FS, FD, &cfg, EVENT_CAP);
    if (!cb) { fputs ("create failed\n", stderr); return 1; }

    // Hardware counters are allowed to start near 2^60; the bridge always
    // differences them as integers before any floating point is used.
    uint64_t s = (UINT64_C (1) << 60) + 1000;
    uint64_t p = (UINT64_C (1) << 60) + 200;
    uint64_t next_event_k = 0;
    int event_seq = 0;

    artsample_t in [BLOCK_IN * CHANNELS];
    artsample_t out [BLOCK_OUT * CHANNELS];

    int produced_total = 0;

    for (int fed = 0; fed < TOTAL_IN; ) {
        int n = TOTAL_IN - fed;
        if (n > BLOCK_IN) n = BLOCK_IN;

        // synthesize a stereo input block (second channel inverted)
        for (int i = 0; i < n; ++i) {
            long m = fed + i;
            artsample_t v = (artsample_t) (0.4 * sin (0.05 * m) + 0.2 * cos (0.013 * m));
            in [i * CHANNELS]     = v;
            in [i * CHANNELS + 1] = -v;
        }

        // Simulate the hardware counters advanced since the last observation.
        // A time-varying +/- drift stands in for two independent clocks.
        double drift = 0.0006 * sin (event_seq * 0.7);
        uint64_t dp = (uint64_t) (n * 97);
        uint64_t ds = (uint64_t) (dp * ((double) FS / FD) * (1.0 + drift));
        s += ds;
        p += dp;

        // Submit an observation that must take effect before output frame
        // next_event_k. It may be queued well ahead of that frame.
        ClockBridgeStatus st0;
        clock_bridge_query (cb, &st0);
        next_event_k = st0.output_frames + 64;

        ClockBridgeEvent ev = { next_event_k, s, p };
        int rc = clock_bridge_submit (cb, &ev);
        if (rc != CLOCK_BRIDGE_OK) { fprintf (stderr, "submit failed: %d\n", rc); return 1; }
        event_seq++;

        ResampleResult r = clock_bridge_process_interleaved (cb, in, n, out, BLOCK_OUT);
        fed += r.input_used;
        produced_total += r.output_generated;
    }

    ClockBridgeStatus st;
    clock_bridge_query (cb, &st);

    printf ("output frames   : %llu (locally counted %d)\n",
            (unsigned long long) st.output_frames, produced_total);
    printf ("position U      : %llu + %.9f source frames\n",
            (unsigned long long) st.position_integer, st.position_fraction);
    printf ("q (current)     : %.9f  nominal q0=%.9f\n",
            st.q, (double) FS / FD);
    printf ("target T        : %.9f  (clamped to q0*[0.998,1.002])\n", st.target);
    printf ("window / pending: %d / %d\n", st.window_size, st.pending_events);

    // Reset returns the bridge to its creation state, ready for a new stream.
    clock_bridge_reset (cb);
    clock_bridge_query (cb, &st);
    printf ("after reset     : frames=%llu U=%llu+%.3f q=%.9f window=%d pending=%d\n",
            (unsigned long long) st.output_frames,
            (unsigned long long) st.position_integer, st.position_fraction,
            st.q, st.window_size, st.pending_events);

    clock_bridge_free (cb);
    return 0;
}
