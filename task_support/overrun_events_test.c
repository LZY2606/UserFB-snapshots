/* Regression test for the libebur128 true-peak overrun event interface.
 *
 * Registers cases in the "normal", "boundary" and "compatibility" groups.
 * The expected events are computed with an independent reference
 * implementation of the library's polyphase FIR interpolator (same 49-tap
 * windowed-sinc coefficients, same group delay correction), applying the
 * documented hysteresis rules on quarter-frame phase coordinates.
 *
 * No main() here: task_review/driver.c provides it.
 */

#include "task_review/check.h"

#include "ebur128.h"

#include <math.h>
#include <stddef.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define REF_TAPS 49
#define REF_FACTOR 4
#define REF_DELAY ((REF_TAPS - 1) / 2) /* group delay in quarter frames */
#define MAX_EVENTS 512

typedef struct {
  unsigned int channel;
  unsigned long long start;
  unsigned long long end;
  unsigned long long peak_pos;
  double peak;
} ref_event;

static double ref_h[REF_TAPS];
static int ref_h_ready = 0;

/* Same coefficient computation as the library's interpolator. */
static void ref_init(void) {
  int j;
  if (ref_h_ready) {
    return;
  }
  for (j = 0; j < REF_TAPS; ++j) {
    double m = (double) j - (double) (REF_TAPS - 1) / 2.0;
    double c = 1.0;
    if (fabs(m) > 0.000001) {
      c = sin(m * M_PI / REF_FACTOR) / (m * M_PI / REF_FACTOR);
    }
    c *= 0.5 * (1 - cos(2 * M_PI * j / (REF_TAPS - 1)));
    if (!(fabs(c) > 0.000001)) {
      c = 0.0; /* the library drops (near-)zero coefficients */
    }
    ref_h[j] = c;
  }
  ref_h_ready = 1;
}

/* Causal interpolator output at output index m = input frame * 4 + phase. */
static float ref_phase(const float* x, size_t n_frames, unsigned long long m) {
  const unsigned int f = (unsigned int) (m % REF_FACTOR);
  const long n = (long) (m / REF_FACTOR);
  double acc = 0.0;
  int j;
  for (j = (int) f; j < REF_TAPS; j += REF_FACTOR) {
    const long k = n - j / REF_FACTOR;
    float xv;
    if (ref_h[j] == 0.0) {
      continue;
    }
    xv = (k >= 0 && k < (long) n_frames) ? x[k] : 0.0f;
    acc += (double) xv * ref_h[j];
  }
  return (float) acc;
}

/* Reference event extraction: hysteresis over the valid quarter-frame
 * coordinates [0, n_frames * 4), events still open at the end are closed
 * at n_frames * 4 (what the finish call does). Output ordered by end
 * phase, ties by channel. */
static size_t ref_extract(const float* const* xf,
                          unsigned int channels,
                          size_t n_frames,
                          double high,
                          double low,
                          ref_event* out,
                          size_t max_out) {
  const unsigned long long total = (unsigned long long) n_frames * REF_FACTOR;
  size_t count = 0;
  unsigned int c;
  for (c = 0; c < channels; ++c) {
    int active = 0;
    unsigned long long start = 0;
    unsigned long long peak_pos = 0;
    unsigned long long p;
    double peak = 0.0;
    for (p = 0; p < total; ++p) {
      const double v = fabs((double) ref_phase(xf[c], n_frames, p + REF_DELAY));
      if (active) {
        if (v <= low) {
          if (count < max_out) {
            out[count].channel = c;
            out[count].start = start;
            out[count].end = p;
            out[count].peak_pos = peak_pos;
            out[count].peak = peak;
          }
          ++count;
          active = 0;
        } else if (v > peak) {
          peak = v;
          peak_pos = p;
        }
      } else if (v > high) {
        active = 1;
        start = p;
        peak = v;
        peak_pos = p;
      }
    }
    if (active) {
      if (count < max_out) {
        out[count].channel = c;
        out[count].start = start;
        out[count].end = total;
        out[count].peak_pos = peak_pos;
        out[count].peak = peak;
      }
      ++count;
    }
  }
  {
    const size_t stored = count < max_out ? count : max_out;
    size_t i;
    for (i = 1; i < stored; ++i) {
      const ref_event key = out[i];
      size_t j = i;
      while (j > 0 && (out[j - 1].end > key.end ||
                       (out[j - 1].end == key.end &&
                        out[j - 1].channel > key.channel))) {
        out[j] = out[j - 1];
        --j;
      }
      out[j] = key;
    }
  }
  return count;
}

static int events_match(const ebur128_overrun_event* got,
                        const ref_event* exp,
                        size_t n) {
  size_t i;
  for (i = 0; i < n; ++i) {
    if (got[i].channel != exp[i].channel || got[i].start != exp[i].start ||
        got[i].end != exp[i].end ||
        got[i].peak_position != exp[i].peak_pos ||
        got[i].peak != exp[i].peak) {
      return 0;
    }
  }
  return 1;
}

/* Consume everything in small batches on purpose. */
static size_t consume_all(ebur128_state* st,
                          ebur128_overrun_event* out,
                          size_t max_out) {
  size_t total = 0;
  while (total < max_out) {
    const size_t n = ebur128_overrun_events_consume(st, out + total, 2);
    if (n == 0) {
      break;
    }
    total += n;
  }
  return total;
}

static void deinterleave(const double* sig,
                         float* const* dst,
                         unsigned int channels,
                         size_t frames) {
  size_t i;
  unsigned int c;
  for (i = 0; i < frames; ++i) {
    for (c = 0; c < channels; ++c) {
      dst[c][i] = (float) sig[i * channels + c];
    }
  }
}

#define MAIN_N 2000
#define MAIN_CH 2

static double main_sig[MAIN_N * MAIN_CH];
static float main_xf[MAIN_CH][MAIN_N];
static ref_event ref_events[MAX_EVENTS];
static ebur128_overrun_event got_events[MAX_EVENTS];

/* Stereo signal with bursts whose samples stay below 0.9 but whose
 * interpolated true peak exceeds it (fs/4 sine, phase pi/4: sample peak
 * is amplitude/sqrt(2)), plus a DC tail that is still over the line when
 * the input ends. */
static void build_main_signal(void) {
  size_t i;
  for (i = 0; i < (size_t) MAIN_N * MAIN_CH; ++i) {
    main_sig[i] = 0.0;
  }
  for (i = 100; i <= 115; ++i) {
    main_sig[i * 2] = 1.0 * sin(M_PI / 2.0 * (double) (i - 100) + M_PI / 4.0);
  }
  for (i = 600; i <= 615; ++i) {
    const double v =
        1.2 * sin(M_PI / 2.0 * (double) (i - 600) + M_PI / 4.0);
    main_sig[i * 2] = v;     /* channel 0 */
    main_sig[i * 2 + 1] = v; /* channel 1: same-phase events */
  }
  for (i = 1995; i <= 1999; ++i) {
    main_sig[i * 2 + 1] = 0.95; /* still open at the end of the input */
  }
}

static int feed_main_signal(ebur128_state* st) {
  static const size_t chunks[] = {480, 777, 200, 543};
  size_t off = 0;
  size_t k;
  for (k = 0; k < sizeof(chunks) / sizeof(chunks[0]); ++k) {
    if (ebur128_add_frames_double(st, main_sig + off * MAIN_CH, chunks[k]) !=
        EBUR128_SUCCESS) {
      return 0;
    }
    off += chunks[k];
  }
  return off == MAIN_N;
}

static int case_reference_match_multichannel(void) {
  const float* xfp[MAIN_CH] = {main_xf[0], main_xf[1]};
  float* xfw[MAIN_CH] = {main_xf[0], main_xf[1]};
  ebur128_state* st;
  size_t ref_count;
  size_t got_count;
  size_t i;
  int overshoot = 0;
  int same_phase_pair = 0;
  double sp0 = 0.0;
  double tp0 = 0.0;

  ref_init();
  build_main_signal();
  deinterleave(main_sig, xfw, MAIN_CH, MAIN_N);
  ref_count = ref_extract(xfp, MAIN_CH, MAIN_N, 0.9, 0.3, ref_events,
                          MAX_EVENTS);
  TASK_CHECK(ref_count > 4 && ref_count < MAX_EVENTS);

  st = ebur128_init(MAIN_CH, 48000, EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(st, 0.9, 0.3, 64) ==
             EBUR128_SUCCESS);
  TASK_CHECK(feed_main_signal(st));

  /* The DC tail event is still open: not yet in the FIFO. */
  TASK_CHECK(ebur128_overrun_events_pending(st) == ref_count - 1);

  /* No sample crosses the high line on channel 0, but the interpolated
   * true peak does. */
  TASK_CHECK(ebur128_sample_peak(st, 0, &sp0) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak(st, 0, &tp0) == EBUR128_SUCCESS);
  TASK_CHECK(sp0 < 0.9);
  TASK_CHECK(tp0 > 0.9);

  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_overrun_events_pending(st) == ref_count);
  TASK_CHECK(ebur128_overrun_events_dropped(st) == 0);

  got_count = consume_all(st, got_events, MAX_EVENTS);
  TASK_CHECK(got_count == ref_count);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 0);
  TASK_CHECK(events_match(got_events, ref_events, ref_count));

  for (i = 0; i < got_count; ++i) {
    if (got_events[i].channel == 0 && got_events[i].peak > 0.9) {
      overshoot = 1; /* interpolation-only overshoot reported */
    }
    if (i > 0 && got_events[i].end == got_events[i - 1].end &&
        got_events[i - 1].channel == 0 && got_events[i].channel == 1) {
      same_phase_pair = 1; /* same end phase ordered by channel */
    }
  }
  TASK_CHECK(overshoot);
  TASK_CHECK(same_phase_pair);

  /* The last event is the DC tail on channel 1, which stays open until
   * the finish padding computes the final quarter-frame phases. */
  TASK_CHECK(got_events[got_count - 1].channel == 1);
  TASK_CHECK(got_events[got_count - 1].start >
             (unsigned long long) 4 * 1990);
  TASK_CHECK(got_events[got_count - 1].end <=
             (unsigned long long) MAIN_N * 4);

  ebur128_destroy(&st);
  return 0;
}

static int case_hysteresis_dip_and_close(void) {
  enum { N = 1000 };
  static double sig[N];
  static float xf[N];
  const float* xfp[1] = {xf};
  ebur128_state* st;
  size_t ref_count;
  size_t got_count;
  size_t i;

  ref_init();
  for (i = 0; i < N; ++i) {
    sig[i] = 0.0;
  }
  sig[200] = 0.5009765625; /* just above the high line: lone impulse event */
  sig[400] = 0.6;
  for (i = 401; i <= 460; ++i) {
    sig[i] = 0.2; /* between the lines: event stays open, no retrigger */
  }
  for (i = 461; i <= 560; ++i) {
    sig[i] = 0.1; /* exactly the low line: closes, and never opens */
  }
  sig[700] = 0.6;
  for (i = 701; i <= 720; ++i) {
    sig[i] = 0.2;
  }
  for (i = 0; i < N; ++i) {
    xf[i] = (float) sig[i];
  }
  ref_count = ref_extract(xfp, 1, N, 0.5, 0.1, ref_events, MAX_EVENTS);
  TASK_CHECK(ref_count == 3);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(st, 0.5, 0.1, 16) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st, sig, 333) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st, sig + 333, 333) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st, sig + 666, 334) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);

  TASK_CHECK(ebur128_overrun_events_pending(st) == 3);
  got_count = consume_all(st, got_events, MAX_EVENTS);
  TASK_CHECK(got_count == 3);
  TASK_CHECK(events_match(got_events, ref_events, 3));
  /* The 0.2 plateaus kept each event open: exactly one event per burst. */
  TASK_CHECK(got_events[1].start >= (unsigned long long) 4 * (400 - 13));
  TASK_CHECK(got_events[1].end <= (unsigned long long) 4 * 470);
  TASK_CHECK(got_events[2].start >= (unsigned long long) 4 * (700 - 13));

  ebur128_destroy(&st);
  return 0;
}

static int case_fifo_overflow_drops_oldest(void) {
  enum { N = 1000 };
  static double sig[N];
  static float xf[N];
  const float* xfp[1] = {xf};
  ebur128_state* st;
  size_t ref_count;
  size_t i;

  ref_init();
  for (i = 0; i < N; ++i) {
    sig[i] = 0.0;
  }
  sig[100] = 0.6;
  sig[300] = 0.6;
  sig[500] = 0.6;
  sig[700] = 0.6;
  for (i = 0; i < N; ++i) {
    xf[i] = (float) sig[i];
  }
  ref_count = ref_extract(xfp, 1, N, 0.5, 0.1, ref_events, MAX_EVENTS);
  TASK_CHECK(ref_count == 4);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(st, 0.5, 0.1, 2) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st, sig, N) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);

  /* Capacity 2, four events: the two oldest are dropped, tracking of the
   * remaining events is unaffected. */
  TASK_CHECK(ebur128_overrun_events_dropped(st) == 2);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 2);
  TASK_CHECK(ebur128_overrun_events_consume(st, got_events, 8) == 2);
  TASK_CHECK(events_match(got_events, ref_events + 2, 2));
  /* A lone 0.6 impulse first crosses the high line one quarter phase
   * before the impulse itself (the FIR's neighbor tap reaches 0.5379). */
  TASK_CHECK(got_events[0].start == (unsigned long long) 4 * 500 - 1);
  TASK_CHECK(got_events[1].start == (unsigned long long) 4 * 700 - 1);
  TASK_CHECK(ebur128_overrun_events_consume(st, got_events, 8) == 0);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 0);
  TASK_CHECK(ebur128_overrun_events_dropped(st) == 2);

  ebur128_destroy(&st);
  return 0;
}

static int case_impulse_coordinates_exact(void) {
  enum { N = 1000 };
  static double sig[N];
  static float xf[N];
  const float* xfp[1] = {xf};
  ebur128_state* st;
  size_t ref_count;
  size_t i;

  ref_init();
  for (i = 0; i < N; ++i) {
    sig[i] = 0.0;
  }
  sig[100] = 0.5;          /* exactly the high line: never opens */
  sig[200] = 0.5009765625; /* 0.5 + 2^-10, exactly representable */
  for (i = 500; i <= 559; ++i) {
    sig[i] = 0.1; /* exactly the low line: never opens */
  }
  for (i = 0; i < N; ++i) {
    xf[i] = (float) sig[i];
  }
  ref_count = ref_extract(xfp, 1, N, 0.5, 0.1, ref_events, MAX_EVENTS);
  TASK_CHECK(ref_count == 1);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(st, 0.5, 0.1, 8) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st, sig, N) == EBUR128_SUCCESS);
  /* The impulse event closes long before the input ends. */
  TASK_CHECK(ebur128_overrun_events_pending(st) == 1);
  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 1);
  TASK_CHECK(ebur128_overrun_events_dropped(st) == 0);

  TASK_CHECK(ebur128_overrun_events_consume(st, got_events, 4) == 1);
  /* Hand-computed coordinates: the group delay correction maps the causal
   * FIR output back onto the input timeline, so the event of a lone
   * impulse at frame 200 spans exactly quarter phases [800, 804). */
  TASK_CHECK(got_events[0].channel == 0);
  TASK_CHECK(got_events[0].start == 800);
  TASK_CHECK(got_events[0].end == 804);
  TASK_CHECK(got_events[0].peak_position == 800);
  TASK_CHECK(got_events[0].peak == (double) (float) 0.5009765625);
  TASK_CHECK(events_match(got_events, ref_events, 1));
  TASK_CHECK(ebur128_overrun_events_consume(st, got_events, 4) == 0);

  ebur128_destroy(&st);
  return 0;
}

static int case_tail_close_on_finish_and_idempotent(void) {
  enum { N = 500 };
  static double sig[N];
  static float xf[N];
  const float* xfp[1] = {xf};
  ebur128_state* st;
  size_t ref_count;
  size_t i;
  double momentary = 0.0;

  ref_init();
  for (i = 0; i < N; ++i) {
    sig[i] = 0.0;
  }
  for (i = 495; i <= 499; ++i) {
    sig[i] = 0.6; /* still over the line when the input ends */
  }
  for (i = 0; i < N; ++i) {
    xf[i] = (float) sig[i];
  }
  ref_count = ref_extract(xfp, 1, N, 0.5, 0.1, ref_events, MAX_EVENTS);
  TASK_CHECK(ref_count == 1);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(st, 0.5, 0.1, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st, sig, 200) == EBUR128_SUCCESS);
  /* Temporary no-input is not a finish. */
  TASK_CHECK(ebur128_add_frames_double(st, sig, 0) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st, sig + 200, 300) ==
             EBUR128_SUCCESS);
  /* A measurement query is not a finish either. */
  TASK_CHECK(ebur128_loudness_momentary(st, &momentary) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 0);

  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 1);
  /* Repeated finish calls have no side effects. */
  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 1);
  TASK_CHECK(ebur128_overrun_events_dropped(st) == 0);

  TASK_CHECK(ebur128_overrun_events_consume(st, got_events, 4) == 1);
  TASK_CHECK(got_events[0].end == (unsigned long long) N * 4);
  TASK_CHECK(events_match(got_events, ref_events, 1));
  TASK_CHECK(ebur128_overrun_events_pending(st) == 0);
  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 0);

  ebur128_destroy(&st);
  return 0;
}

static int case_zero_capacity_and_validation(void) {
  enum { N = 500 };
  static double sig[N];
  ebur128_state* st;
  ebur128_state* st2;
  ebur128_state* st3;
  ebur128_state* st4;
  size_t i;

  for (i = 0; i < N; ++i) {
    sig[i] = 0.0;
  }
  sig[100] = 0.6;
  sig[300] = 0.6;

  /* Capacity zero: every finished event is dropped and counted. */
  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(st, 0.5, 0.1, 0) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st, sig, N) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_overrun_events_dropped(st) == 2);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 0);
  TASK_CHECK(ebur128_overrun_events_consume(st, got_events, 4) == 0);
  ebur128_destroy(&st);

  /* Queries and finish on a state without events enabled. */
  st2 = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st2 != NULL);
  TASK_CHECK(ebur128_overrun_events_pending(st2) == 0);
  TASK_CHECK(ebur128_overrun_events_dropped(st2) == 0);
  TASK_CHECK(ebur128_overrun_events_consume(st2, got_events, 4) == 0);
  TASK_CHECK(ebur128_finish_overrun_events(st2) == EBUR128_ERROR_INVALID_MODE);
  /* Invalid configurations are rejected. */
  TASK_CHECK(ebur128_enable_overrun_events(st2, 0.1, 0.5, 4) ==
             EBUR128_ERROR_INVALID_MODE); /* high < low */
  TASK_CHECK(ebur128_enable_overrun_events(st2, 0.0, 0.0, 4) ==
             EBUR128_ERROR_INVALID_MODE); /* high == 0 */
  TASK_CHECK(ebur128_enable_overrun_events(st2, 0.5, -0.1, 4) ==
             EBUR128_ERROR_INVALID_MODE); /* low < 0 */
  TASK_CHECK(ebur128_enable_overrun_events(st2, NAN, 0.1, 4) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(ebur128_enable_overrun_events(st2, 0.5, 0.1, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_enable_overrun_events(st2, 0.5, 0.1, 4) ==
             EBUR128_ERROR_INVALID_MODE); /* already enabled */
  ebur128_destroy(&st2);

  /* Only the 48 kHz true peak mode is supported. */
  st3 = ebur128_init(1, 44100, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st3 != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(st3, 0.5, 0.1, 4) ==
             EBUR128_ERROR_INVALID_MODE);
  ebur128_destroy(&st3);

  st4 = ebur128_init(1, 48000, EBUR128_MODE_I);
  TASK_CHECK(st4 != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(st4, 0.5, 0.1, 4) ==
             EBUR128_ERROR_INVALID_MODE);
  ebur128_destroy(&st4);

  return 0;
}

static int case_legacy_readings_unaffected(void) {
  ebur128_state* a;
  ebur128_state* b;
  int rep;
  double la = 0.0, lb = 0.0;
  double ma = 0.0, mb = 0.0;
  double sa0 = 0.0, sb0 = 0.0, sa1 = 0.0, sb1 = 0.0;
  double ta0 = 0.0, tb0 = 0.0, ta1 = 0.0, tb1 = 0.0;
  double pa0 = 0.0, pb0 = 0.0;

  build_main_signal();

  a = ebur128_init(MAIN_CH, 48000, EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
  b = ebur128_init(MAIN_CH, 48000, EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(a != NULL && b != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(a, 0.9, 0.3, MAX_EVENTS) ==
             EBUR128_SUCCESS);

  for (rep = 0; rep < 10; ++rep) {
    TASK_CHECK(feed_main_signal(a));
    TASK_CHECK(feed_main_signal(b));
  }

  /* The classic measurements are identical with events on and off. */
  TASK_CHECK(ebur128_loudness_global(a, &la) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(b, &lb) == EBUR128_SUCCESS);
  TASK_CHECK(la == lb);
  TASK_CHECK(ebur128_loudness_momentary(a, &ma) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_momentary(b, &mb) == EBUR128_SUCCESS);
  TASK_CHECK(ma == mb);
  TASK_CHECK(ebur128_sample_peak(a, 0, &sa0) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_sample_peak(b, 0, &sb0) == EBUR128_SUCCESS);
  TASK_CHECK(sa0 == sb0);
  TASK_CHECK(ebur128_sample_peak(a, 1, &sa1) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_sample_peak(b, 1, &sb1) == EBUR128_SUCCESS);
  TASK_CHECK(sa1 == sb1);
  TASK_CHECK(ebur128_true_peak(a, 0, &ta0) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak(b, 0, &tb0) == EBUR128_SUCCESS);
  TASK_CHECK(ta0 == tb0);
  TASK_CHECK(ebur128_true_peak(a, 1, &ta1) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak(b, 1, &tb1) == EBUR128_SUCCESS);
  TASK_CHECK(ta1 == tb1);
  TASK_CHECK(ebur128_prev_true_peak(a, 0, &pa0) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_prev_true_peak(b, 0, &pb0) == EBUR128_SUCCESS);
  TASK_CHECK(pa0 == pb0);

  /* The finish zero padding must not leak into the old measurements. */
  TASK_CHECK(ebur128_finish_overrun_events(a) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(a, &la) == EBUR128_SUCCESS);
  TASK_CHECK(la == lb);
  TASK_CHECK(ebur128_loudness_momentary(a, &ma) == EBUR128_SUCCESS);
  TASK_CHECK(ma == mb);
  TASK_CHECK(ebur128_sample_peak(a, 0, &sa0) == EBUR128_SUCCESS);
  TASK_CHECK(sa0 == sb0);
  TASK_CHECK(ebur128_true_peak(a, 0, &ta0) == EBUR128_SUCCESS);
  TASK_CHECK(ta0 == tb0);
  TASK_CHECK(ebur128_true_peak(a, 1, &ta1) == EBUR128_SUCCESS);
  TASK_CHECK(ta1 == tb1);

  ebur128_destroy(&a);
  ebur128_destroy(&b);
  return 0;
}

static int case_parameter_lock(void) {
  static double imp[64 * 2]; /* 64 frames, 2 channels */
  ebur128_state* st;
  ebur128_state* st2;
  size_t i;

  for (i = 0; i < 64 * 2; ++i) {
    imp[i] = 0.0;
  }
  imp[10 * 2] = 0.99; /* frame 10, channel 0 */

  st = ebur128_init(2, 48000, EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_enable_overrun_events(st, 0.9, 0.1, 4) ==
             EBUR128_SUCCESS);

  /* Sample rate and channel count are fixed while events are enabled:
   * change requests are rejected and the current state is preserved. */
  TASK_CHECK(ebur128_change_parameters(st, 1, 48000) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(st->channels == 2 && st->samplerate == 48000);
  TASK_CHECK(ebur128_change_parameters(st, 2, 44100) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(st->channels == 2 && st->samplerate == 48000);
  TASK_CHECK(ebur128_change_parameters(st, 3, 96000) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(st->channels == 2 && st->samplerate == 48000);
  TASK_CHECK(ebur128_change_parameters(st, 2, 48000) ==
             EBUR128_ERROR_NO_CHANGE);

  /* The state is still fully functional after the rejected requests. */
  TASK_CHECK(ebur128_add_frames_double(st, imp, 64) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_finish_overrun_events(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_overrun_events_pending(st) == 1);
  TASK_CHECK(ebur128_overrun_events_consume(st, got_events, 1) == 1);
  TASK_CHECK(got_events[0].start == 40);
  TASK_CHECK(got_events[0].end == 44);
  ebur128_destroy(&st);

  /* Without events enabled the same change goes through. */
  st2 = ebur128_init(2, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st2 != NULL);
  TASK_CHECK(ebur128_change_parameters(st2, 1, 48000) == EBUR128_SUCCESS);
  TASK_CHECK(st2->channels == 1);
  ebur128_destroy(&st2);

  return 0;
}

static int case_four_pcm_formats_identical(void) {
  enum { N = 800 };
  static double dsig[N];
  static short ssig[N];
  static int isig[N];
  static float fsig[N];
  static float xf[N];
  const float* xfp[1] = {xf};
  ebur128_state* st_short;
  ebur128_state* st_int;
  ebur128_state* st_float;
  ebur128_state* st_double;
  static ebur128_overrun_event ev_short[8];
  static ebur128_overrun_event ev_int[8];
  static ebur128_overrun_event ev_float[8];
  static ebur128_overrun_event ev_double[8];
  size_t ref_count;
  size_t i;
  double ps = 0.0, pi = 0.0, pf = 0.0, pd = 0.0;
  double ts = 0.0, ti = 0.0, tf = 0.0, td = 0.0;

  ref_init();
  for (i = 0; i < N; ++i) {
    dsig[i] = 0.0;
  }
  /* All values are exactly representable in every PCM format, so all four
   * paths must produce bit-identical events. */
  dsig[100] = 0.625;
  dsig[300] = 0.75;
  dsig[500] = 0.625;
  for (i = 501; i <= 520; ++i) {
    dsig[i] = 0.25;
  }
  for (i = 521; i <= 559; ++i) {
    dsig[i] = 0.0625;
  }
  for (i = 0; i < N; ++i) {
    ssig[i] = (short) (dsig[i] * 32768.0);
    isig[i] = (int) (dsig[i] * 2147483648.0);
    fsig[i] = (float) dsig[i];
    xf[i] = (float) dsig[i];
  }
  ref_count = ref_extract(xfp, 1, N, 0.5, 0.1, ref_events, MAX_EVENTS);
  TASK_CHECK(ref_count == 3);

  st_short = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  st_int = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  st_float = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  st_double = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st_short && st_int && st_float && st_double);
  TASK_CHECK(ebur128_enable_overrun_events(st_short, 0.5, 0.1, 8) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_enable_overrun_events(st_int, 0.5, 0.1, 8) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_enable_overrun_events(st_float, 0.5, 0.1, 8) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_enable_overrun_events(st_double, 0.5, 0.1, 8) ==
             EBUR128_SUCCESS);

  TASK_CHECK(ebur128_add_frames_short(st_short, ssig, N) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_int(st_int, isig, N) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st_float, fsig, N) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st_double, dsig, N) ==
             EBUR128_SUCCESS);

  TASK_CHECK(ebur128_finish_overrun_events(st_short) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_finish_overrun_events(st_int) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_finish_overrun_events(st_float) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_finish_overrun_events(st_double) == EBUR128_SUCCESS);

  TASK_CHECK(consume_all(st_short, ev_short, 8) == ref_count);
  TASK_CHECK(consume_all(st_int, ev_int, 8) == ref_count);
  TASK_CHECK(consume_all(st_float, ev_float, 8) == ref_count);
  TASK_CHECK(consume_all(st_double, ev_double, 8) == ref_count);

  TASK_CHECK(events_match(ev_short, ref_events, ref_count));
  TASK_CHECK(events_match(ev_int, ref_events, ref_count));
  TASK_CHECK(events_match(ev_float, ref_events, ref_count));
  TASK_CHECK(events_match(ev_double, ref_events, ref_count));

  TASK_CHECK(ebur128_sample_peak(st_short, 0, &ps) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_sample_peak(st_int, 0, &pi) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_sample_peak(st_float, 0, &pf) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_sample_peak(st_double, 0, &pd) == EBUR128_SUCCESS);
  TASK_CHECK(ps == pi && pi == pf && pf == pd);
  TASK_CHECK(ebur128_true_peak(st_short, 0, &ts) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak(st_int, 0, &ti) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak(st_float, 0, &tf) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak(st_double, 0, &td) == EBUR128_SUCCESS);
  TASK_CHECK(ts == ti && ti == tf && tf == td);

  ebur128_destroy(&st_short);
  ebur128_destroy(&st_int);
  ebur128_destroy(&st_float);
  ebur128_destroy(&st_double);
  return 0;
}

const struct task_case task_cases[] = {
    {"normal", "reference_match_multichannel",
     case_reference_match_multichannel},
    {"normal", "hysteresis_dip_and_close", case_hysteresis_dip_and_close},
    {"normal", "fifo_overflow_drops_oldest", case_fifo_overflow_drops_oldest},
    {"boundary", "impulse_coordinates_exact", case_impulse_coordinates_exact},
    {"boundary", "tail_close_on_finish_and_idempotent",
     case_tail_close_on_finish_and_idempotent},
    {"boundary", "zero_capacity_and_validation",
     case_zero_capacity_and_validation},
    {"compatibility", "legacy_readings_unaffected",
     case_legacy_readings_unaffected},
    {"compatibility", "parameter_lock", case_parameter_lock},
    {"compatibility", "four_pcm_formats_identical",
     case_four_pcm_formats_identical},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
