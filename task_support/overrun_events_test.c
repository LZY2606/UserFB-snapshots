/*
 * Regression tests for the optional true peak overrun event interface.
 *
 * The cases below use an independent, self-contained polyphase FIR
 * reference (same 49-tap / 4x design as libebur128, but written from
 * scratch here) to generate the expected quarter-frame phase stream, then
 * compare the library's hysteresis events against it.
 */

#include "task_review/check.h"

#include <math.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "ebur128.h"

#define REF_TAPS 49
#define REF_FACTOR 4
#define REF_DELAY ((REF_TAPS + REF_FACTOR - 1) / REF_FACTOR)
#define REF_GROUP_DELAY ((REF_TAPS - 1) / 2)
#define REF_ALMOST_ZERO 0.000001

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct {
  unsigned int count;
  unsigned int index[REF_DELAY];
  double coeff[REF_DELAY];
} ref_phase_filter;

static void ref_build(ref_phase_filter filters[REF_FACTOR]) {
  unsigned int j;
  for (j = 0; j < REF_TAPS; ++j) {
    double m = (double) j - (double) (REF_TAPS - 1) / 2.0;
    double c = 1.0;
    unsigned int f;
    unsigned int t;
    if (fabs(m) > REF_ALMOST_ZERO) {
      c = sin(m * M_PI / REF_FACTOR) / (m * M_PI / REF_FACTOR);
    }
    c *= 0.5 * (1.0 - cos(2.0 * M_PI * (double) j / (REF_TAPS - 1)));
    if (fabs(c) <= REF_ALMOST_ZERO) {
      continue;
    }
    f = j % REF_FACTOR;
    t = filters[f].count++;
    filters[f].coeff[t] = c;
    filters[f].index[t] = j / REF_FACTOR;
  }
}

/* Generates the aligned oversampled phase stream (causal coordinate minus
 * the group delay) for one channel.  Returns frames*4 doubles indexed by
 * aligned quarter-frame phase; negative aligned phases (the invalid left
 * side) are skipped just like the library's hysteresis.  Callers pad the
 * input with REF_DELAY zero frames when they need the flushed tail. */
static double* ref_phases(const float* in, size_t frames) {
  ref_phase_filter filters[REF_FACTOR];
  float* z;
  double* out;
  unsigned int zi = 0;
  size_t frame;
  unsigned int f;

  memset(filters, 0, sizeof(filters));
  ref_build(filters);
  z = (float*) calloc(REF_DELAY, sizeof(float));
  out = (double*) calloc(frames * REF_FACTOR, sizeof(double));
  if (!z || !out) {
    free(z);
    free(out);
    return NULL;
  }

  for (frame = 0; frame < frames; ++frame) {
    z[zi] = in[frame];
    for (f = 0; f < REF_FACTOR; ++f) {
      double acc = 0.0;
      unsigned int t;
      long causal;
      long aligned;
      float sample;
      for (t = 0; t < filters[f].count; ++t) {
        int i = (int) zi - (int) filters[f].index[t];
        if (i < 0) {
          i += REF_DELAY;
        }
        acc += (double) z[i] * filters[f].coeff[t];
      }
      /* Mirror the library, which hands (float) acc to the reducer. */
      sample = (float) acc;
      causal = (long) (frame * REF_FACTOR + f);
      aligned = causal - REF_GROUP_DELAY;
      if (aligned >= 0 && aligned < (long) (frames * REF_FACTOR)) {
        out[aligned] = (double) sample;
      }
    }
    zi++;
    if (zi == REF_DELAY) {
      zi = 0;
    }
  }
  free(z);
  return out;
}

typedef struct {
  unsigned long start;
  unsigned long peak;
  unsigned long end;
  double peak_value;
} ref_event;

/* Independent hysteresis implementation over the aligned phase stream. */
static size_t ref_events(const double* phases, size_t phase_count,
                         double high, double low, ref_event* out,
                         size_t max_out) {
  size_t used = 0;
  int active = 0;
  unsigned long start = 0;
  unsigned long peak = 0;
  double peak_value = 0.0;
  size_t p;

  for (p = 0; p < phase_count; ++p) {
    double absolute = fabs(phases[p]);
    if (!active) {
      if (absolute > high) {
        active = 1;
        start = (unsigned long) p;
        peak = (unsigned long) p;
        peak_value = absolute;
      }
    } else {
      if (absolute > peak_value) {
        peak_value = absolute;
        peak = (unsigned long) p;
      }
      if (absolute <= low) {
        TASK_CHECK(used < max_out);
        out[used].start = start;
        out[used].peak = peak;
        out[used].end = (unsigned long) p;
        out[used].peak_value = peak_value;
        used++;
        active = 0;
      }
    }
  }
  return used;
}

/* Builds the canonical short pulse: two 0.9 samples, rest zero.  The
 * integer sample maximum (0.9) stays below the 1.0 high threshold while
 * the interpolated phases overshoot it. */
static void make_pulse(float* buf, size_t frames,
                       size_t pulse_frame, unsigned int channels,
                       unsigned int active_channel) {
  size_t i;
  unsigned int c;
  memset(buf, 0, frames * channels * sizeof(float));
  for (i = 0; i < frames; ++i) {
    if (i != pulse_frame && i != pulse_frame + 1) {
      continue;
    }
    for (c = 0; c < channels; ++c) {
      if (active_channel == c || active_channel == UINT_MAX) {
        buf[i * channels + c] = 0.9f;
      }
    }
  }
}

#define PULSE_FRAMES 40
#define HIGH_THRESHOLD 1.0
#define LOW_THRESHOLD 0.5

static int run_pulse_interp_only(void) {
  float in[PULSE_FRAMES];
  float padded[PULSE_FRAMES + REF_DELAY];
  double* phases;
  double* padded_phases;
  ref_event expected[8];
  size_t expected_count;
  size_t integer_over = 0;
  size_t interp_over = 0;
  size_t i;
  ebur128_state* st;
  ebur128_true_peak_event events[8];
  size_t pending = 0;
  size_t consumed = 0;
  size_t dropped = 0;

  make_pulse(in, PULSE_FRAMES, 10, 1, 0);

  for (i = 0; i < PULSE_FRAMES; ++i) {
    if (fabs(in[i]) > HIGH_THRESHOLD) {
      integer_over++;
    }
  }

  memset(padded, 0, sizeof(padded));
  memcpy(padded, in, sizeof(in));
  padded_phases = ref_phases(padded, PULSE_FRAMES + REF_DELAY);
  TASK_CHECK(padded_phases != NULL);
  for (i = 0; i < PULSE_FRAMES * REF_FACTOR; ++i) {
    if (fabs(padded_phases[i]) > HIGH_THRESHOLD) {
      interp_over++;
    }
  }
  /* The defining property: no integer sample crosses, interpolation does. */
  TASK_CHECK(integer_over == 0);
  TASK_CHECK(interp_over > 0);

  expected_count = ref_events(padded_phases, PULSE_FRAMES * REF_FACTOR,
                              HIGH_THRESHOLD, LOW_THRESHOLD, expected, 8);
  TASK_CHECK(expected_count == 1);
  TASK_CHECK(expected[0].peak_value > HIGH_THRESHOLD);
  /* Known shape of the two-sample 0.9 pulse. */
  TASK_CHECK(expected[0].start == 41);
  TASK_CHECK(expected[0].peak == 42);
  TASK_CHECK(expected[0].end == 46);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, in, PULSE_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 1);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 8, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);
  TASK_CHECK(events[0].channel == 0);
  TASK_CHECK(events[0].start_phase == expected[0].start);
  TASK_CHECK(events[0].peak_phase == expected[0].peak);
  TASK_CHECK(events[0].end_phase == expected[0].end);
  TASK_CHECK(fabs(events[0].peak_value - expected[0].peak_value) < 1e-12);
  TASK_CHECK(ebur128_true_peak_events_dropped(st, &dropped) ==
             EBUR128_SUCCESS);
  TASK_CHECK(dropped == 0);

  /* Streaming-only phases must agree with the reference too. */
  phases = ref_phases(in, PULSE_FRAMES);
  TASK_CHECK(phases != NULL);
  TASK_CHECK(phases[42] == padded_phases[42]);
  free(phases);
  free(padded_phases);
  ebur128_destroy(&st);
  return 0;
}

static int run_same_phase_multichannel(void) {
  float in[PULSE_FRAMES * 2];
  ebur128_state* st;
  ebur128_true_peak_event events[8];
  size_t pending = 0;
  size_t consumed = 0;

  make_pulse(in, PULSE_FRAMES, 10, 2, UINT_MAX);

  st = ebur128_init(2, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 8) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, in, PULSE_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 2);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 8, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 2);
  /* Same end phase on both channels: channel number breaks the tie. */
  TASK_CHECK(events[0].channel == 0);
  TASK_CHECK(events[1].channel == 1);
  TASK_CHECK(events[0].end_phase == events[1].end_phase);
  TASK_CHECK(events[0].start_phase == 41);
  TASK_CHECK(events[0].peak_phase == 42);
  TASK_CHECK(events[0].end_phase == 46);
  TASK_CHECK(events[1].start_phase == 41);
  TASK_CHECK(events[1].peak_phase == 42);
  TASK_CHECK(events[1].end_phase == 46);
  TASK_CHECK(fabs(events[0].peak_value - events[1].peak_value) < 1e-12);

  ebur128_destroy(&st);
  return 0;
}

static int run_hysteresis_band(void) {
  /* High threshold 1.12 sits between phase 41 (1.0666) and the peak
   * (1.1264); without hysteresis the event would close at phase 43, but
   * the low threshold 0.5 keeps it open until phase 46. */
  float in[PULSE_FRAMES];
  float padded[PULSE_FRAMES + REF_DELAY];
  double* phases;
  ref_event expected[8];
  size_t expected_count;
  ebur128_state* st;
  ebur128_true_peak_event events[8];
  size_t consumed = 0;

  make_pulse(in, PULSE_FRAMES, 10, 1, 0);
  memset(padded, 0, sizeof(padded));
  memcpy(padded, in, sizeof(in));
  phases = ref_phases(padded, PULSE_FRAMES + REF_DELAY);
  TASK_CHECK(phases != NULL);
  expected_count = ref_events(phases, PULSE_FRAMES * REF_FACTOR, 1.12,
                              LOW_THRESHOLD, expected, 8);
  TASK_CHECK(expected_count == 1);
  TASK_CHECK(expected[0].start == 42);
  TASK_CHECK(expected[0].end == 46);
  /* Phases 43..45 are at or below the high threshold but above the low
   * one, proving the event survives the in-band region. */
  TASK_CHECK(fabs(phases[43]) <= 1.12 && fabs(phases[43]) > LOW_THRESHOLD);
  TASK_CHECK(fabs(phases[45]) <= 1.12 && fabs(phases[45]) > LOW_THRESHOLD);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, 1.12, LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, in, PULSE_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 8, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);
  TASK_CHECK(events[0].start_phase == 42);
  TASK_CHECK(events[0].peak_phase == 42);
  TASK_CHECK(events[0].end_phase == 46);

  free(phases);
  ebur128_destroy(&st);
  return 0;
}

static int run_partial_consume(void) {
  /* Long enough that the event closes during streaming, before finish. */
  float in[PULSE_FRAMES * 2];
  ebur128_state* st;
  ebur128_true_peak_event events[8];
  size_t pending = 99;
  size_t consumed = 0;

  make_pulse(in, PULSE_FRAMES, 10, 1, 0);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 8) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, in, PULSE_FRAMES) ==
             EBUR128_SUCCESS);
  /* Event closes at phase 46, well inside the streamed range. */
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 1);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 1, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);
  TASK_CHECK(events[0].end_phase == 46);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 0);
  /* Batched querying does not manufacture events; finishing adds nothing. */
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 0);

  ebur128_destroy(&st);
  return 0;
}

static int run_tail_flush(void) {
  /* Only 14 input frames: streaming cannot reach aligned phase 41 yet,
   * so the event only appears after the zero-padded finish. */
  enum { TAIL_FRAMES = 14 };
  float in[TAIL_FRAMES];
  float padded[TAIL_FRAMES + REF_DELAY];
  double* phases;
  ref_event expected[8];
  size_t expected_count;
  ebur128_state* st;
  ebur128_true_peak_event events[8];
  size_t pending = 99;
  size_t consumed = 0;

  make_pulse(in, TAIL_FRAMES, 10, 1, 0);
  memset(padded, 0, sizeof(padded));
  memcpy(padded, in, sizeof(in));
  phases = ref_phases(padded, TAIL_FRAMES + REF_DELAY);
  TASK_CHECK(phases != NULL);
  expected_count = ref_events(phases, TAIL_FRAMES * REF_FACTOR,
                              HIGH_THRESHOLD, LOW_THRESHOLD, expected, 8);
  TASK_CHECK(expected_count == 1);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, in, TAIL_FRAMES) ==
             EBUR128_SUCCESS);
  /* Still open / not yet observable before finalization. */
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 0);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 1);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 8, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);
  TASK_CHECK(events[0].start_phase == expected[0].start);
  TASK_CHECK(events[0].peak_phase == expected[0].peak);
  TASK_CHECK(events[0].end_phase == expected[0].end);
  TASK_CHECK(events[0].end_phase < (unsigned long) TAIL_FRAMES * 4);

  free(phases);
  ebur128_destroy(&st);
  return 0;
}

static int run_repeated_finish(void) {
  enum { TAIL_FRAMES = 14 };
  float in[TAIL_FRAMES];
  ebur128_state* st;
  ebur128_true_peak_event events[8];
  size_t pending = 0;
  size_t consumed = 0;
  size_t dropped = 0;
  double loudness = 0.0;

  make_pulse(in, TAIL_FRAMES, 10, 1, 0);

  st = ebur128_init(1, 48000,
                    EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, in, TAIL_FRAMES) ==
             EBUR128_SUCCESS);

  /* Empty input and measurement queries must not finalize. */
  TASK_CHECK(ebur128_add_frames_float(st, in, 0) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(st, &loudness) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 0);

  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 1);
  /* Repeated finalization is a no-op. */
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 1);
  TASK_CHECK(ebur128_true_peak_events_dropped(st, &dropped) ==
             EBUR128_SUCCESS);
  TASK_CHECK(dropped == 0);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 8, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);

  ebur128_destroy(&st);
  return 0;
}

static int run_fifo_overflow(void) {
  enum {
    OVERFLOW_FRAMES = 120,
    PULSE_COUNT = 4,
    CAPACITY = 1
  };
  static const size_t pulse_starts[PULSE_COUNT] = {10, 40, 70, 100};
  float in[OVERFLOW_FRAMES];
  float padded[OVERFLOW_FRAMES + REF_DELAY];
  double* phases;
  ref_event expected[16];
  size_t expected_count;
  ebur128_state* st;
  ebur128_true_peak_event events[8];
  size_t pending = 0;
  size_t consumed = 0;
  size_t dropped = 0;
  int k;

  memset(in, 0, sizeof(in));
  for (k = 0; k < PULSE_COUNT; ++k) {
    in[pulse_starts[k]] = 0.9f;
    in[pulse_starts[k] + 1] = 0.9f;
  }
  memset(padded, 0, sizeof(padded));
  memcpy(padded, in, sizeof(in));
  phases = ref_phases(padded, OVERFLOW_FRAMES + REF_DELAY);
  TASK_CHECK(phases != NULL);
  expected_count = ref_events(phases, OVERFLOW_FRAMES * REF_FACTOR,
                              HIGH_THRESHOLD, LOW_THRESHOLD, expected, 16);
  TASK_CHECK(expected_count == PULSE_COUNT);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD,
                                             CAPACITY) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, in, OVERFLOW_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);

  TASK_CHECK(ebur128_true_peak_events_dropped(st, &dropped) ==
             EBUR128_SUCCESS);
  TASK_CHECK(dropped == PULSE_COUNT - CAPACITY);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == CAPACITY);

  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 8, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == CAPACITY);
  /* The newest completed event survives; the older three were dropped. */
  TASK_CHECK(events[0].start_phase == expected[PULSE_COUNT - 1].start);
  TASK_CHECK(events[0].peak_phase == expected[PULSE_COUNT - 1].peak);
  TASK_CHECK(events[0].end_phase == expected[PULSE_COUNT - 1].end);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 0);
  /* Dropped counter is sticky and still reports the historical losses. */
  TASK_CHECK(ebur128_true_peak_events_dropped(st, &dropped) ==
             EBUR128_SUCCESS);
  TASK_CHECK(dropped == PULSE_COUNT - CAPACITY);

  free(phases);
  ebur128_destroy(&st);
  return 0;
}

static int run_enable_guards(void) {
  ebur128_state* no_tp;
  ebur128_state* wrong_rate;
  ebur128_state* st;
  ebur128_true_peak_event events[4];
  float in[PULSE_FRAMES];
  size_t consumed = 0;

  /* TRUE_PEAK mode is required. */
  no_tp = ebur128_init(1, 48000, EBUR128_MODE_M);
  TASK_CHECK(no_tp != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(no_tp, 1.0, 0.5, 4) ==
             EBUR128_ERROR_INVALID_MODE);
  ebur128_destroy(&no_tp);

  /* Only the 48 kHz tier is supported. */
  wrong_rate = ebur128_init(1, 44100, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(wrong_rate != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(wrong_rate, 1.0, 0.5, 4) ==
             EBUR128_ERROR_INVALID_STATE);
  ebur128_destroy(&wrong_rate);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  /* Threshold and capacity validation. */
  TASK_CHECK(ebur128_true_peak_events_enable(st, 0.5, 1.0, 4) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(ebur128_true_peak_events_enable(st, 1.0, 0.5, 0) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(ebur128_true_peak_events_enable(st, 1.0, 0.5, 4) ==
             EBUR128_SUCCESS);
  /* Enabling twice is rejected. */
  TASK_CHECK(ebur128_true_peak_events_enable(st, 1.0, 0.5, 4) ==
             EBUR128_ERROR_INVALID_MODE);

  /* Parameter changes are rejected and leave the state usable. */
  TASK_CHECK(ebur128_change_parameters(st, 2, 48000) ==
             EBUR128_ERROR_INVALID_STATE);
  TASK_CHECK(ebur128_change_parameters(st, 1, 44100) ==
             EBUR128_ERROR_INVALID_STATE);
  TASK_CHECK(ebur128_change_parameters(st, 1, 48000) ==
             EBUR128_ERROR_NO_CHANGE);

  make_pulse(in, PULSE_FRAMES, 10, 1, 0);
  TASK_CHECK(ebur128_add_frames_float(st, in, PULSE_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 4, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);
  TASK_CHECK(events[0].start_phase == 41);

  /* Event queries on a non-enabled state fail. */
  ebur128_destroy(&st);
  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_finish(st) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &consumed) ==
             EBUR128_ERROR_INVALID_MODE);
  ebur128_destroy(&st);
  return 0;
}

static int run_quiet_no_events(void) {
  enum { QUIET_FRAMES = 32 };
  float in[QUIET_FRAMES];
  ebur128_state* st;
  size_t pending = 99;
  size_t dropped = 99;

  memset(in, 0, sizeof(in));
  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, in, QUIET_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 0);
  TASK_CHECK(ebur128_true_peak_events_dropped(st, &dropped) ==
             EBUR128_SUCCESS);
  TASK_CHECK(dropped == 0);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_pending(st, &pending) ==
             EBUR128_SUCCESS);
  TASK_CHECK(pending == 0);

  ebur128_destroy(&st);
  return 0;
}

static int run_readings_unchanged(void) {
  float in[PULSE_FRAMES];
  ebur128_state* enabled;
  ebur128_state* plain;
  double enabled_loudness;
  double plain_loudness;
  double enabled_sample_peak;
  double plain_sample_peak;
  double enabled_true_peak;
  double plain_true_peak;
  double enabled_prev_sp;
  double plain_prev_sp;
  double enabled_prev_tp;
  double plain_prev_tp;

  make_pulse(in, PULSE_FRAMES, 10, 1, 0);

  enabled = ebur128_init(1, 48000,
                         EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
  plain = ebur128_init(1, 48000,
                       EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(enabled != NULL);
  TASK_CHECK(plain != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(enabled, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);

  /* Same chunked feeding on both states. */
  TASK_CHECK(ebur128_add_frames_float(enabled, in, 13) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(plain, in, 13) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(enabled, in + 13,
                                      PULSE_FRAMES - 13) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(plain, in + 13,
                                      PULSE_FRAMES - 13) ==
             EBUR128_SUCCESS);

  TASK_CHECK(ebur128_loudness_global(enabled, &enabled_loudness) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(plain, &plain_loudness) ==
             EBUR128_SUCCESS);
  TASK_CHECK(enabled_loudness == plain_loudness);

  TASK_CHECK(ebur128_sample_peak(enabled, 0, &enabled_sample_peak) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_sample_peak(plain, 0, &plain_sample_peak) ==
             EBUR128_SUCCESS);
  TASK_CHECK(enabled_sample_peak == plain_sample_peak);
  /* Float input 0.9f is stored as ~0.899999976; compare with tolerance. */
  TASK_CHECK(fabs(enabled_sample_peak - 0.9) < 1e-6);

  TASK_CHECK(ebur128_true_peak(enabled, 0, &enabled_true_peak) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak(plain, 0, &plain_true_peak) ==
             EBUR128_SUCCESS);
  TASK_CHECK(enabled_true_peak == plain_true_peak);

  TASK_CHECK(ebur128_prev_sample_peak(enabled, 0, &enabled_prev_sp) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_prev_sample_peak(plain, 0, &plain_prev_sp) ==
             EBUR128_SUCCESS);
  TASK_CHECK(enabled_prev_sp == plain_prev_sp);
  TASK_CHECK(ebur128_prev_true_peak(enabled, 0, &enabled_prev_tp) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_prev_true_peak(plain, 0, &plain_prev_tp) ==
             EBUR128_SUCCESS);
  TASK_CHECK(enabled_prev_tp == plain_prev_tp);

  /* Finalization pads with zeros; the legacy measurements must not move. */
  TASK_CHECK(ebur128_true_peak_events_finish(enabled) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(enabled, &enabled_loudness) ==
             EBUR128_SUCCESS);
  TASK_CHECK(enabled_loudness == plain_loudness);
  TASK_CHECK(ebur128_sample_peak(enabled, 0, &enabled_sample_peak) ==
             EBUR128_SUCCESS);
  TASK_CHECK(enabled_sample_peak == plain_sample_peak);
  TASK_CHECK(ebur128_true_peak(enabled, 0, &enabled_true_peak) ==
             EBUR128_SUCCESS);
  TASK_CHECK(enabled_true_peak == plain_true_peak);
  TASK_CHECK(ebur128_prev_true_peak(enabled, 0, &enabled_prev_tp) ==
             EBUR128_SUCCESS);
  TASK_CHECK(enabled_prev_tp == plain_prev_tp);

  ebur128_destroy(&enabled);
  ebur128_destroy(&plain);
  return 0;
}

static int run_four_pcm_formats(void) {
  float fin[PULSE_FRAMES];
  double din[PULSE_FRAMES];
  short sin[PULSE_FRAMES];
  int iin[PULSE_FRAMES];
  size_t i;
  const size_t expected_phases[3] = {41, 42, 46};
  ebur128_true_peak_event events[4];
  size_t consumed = 0;
  ebur128_state* st;

  make_pulse(fin, PULSE_FRAMES, 10, 1, 0);
  for (i = 0; i < PULSE_FRAMES; ++i) {
    din[i] = (double) fin[i];
    sin[i] = (short) (fin[i] * 32768.0);
    iin[i] = (int) (fin[i] * 2147483648.0);
  }

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, fin, PULSE_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 4, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);
  TASK_CHECK(events[0].start_phase == expected_phases[0]);
  TASK_CHECK(events[0].peak_phase == expected_phases[1]);
  TASK_CHECK(events[0].end_phase == expected_phases[2]);
  TASK_CHECK(events[0].peak_value > HIGH_THRESHOLD);
  ebur128_destroy(&st);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(st, din, PULSE_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 4, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);
  TASK_CHECK(events[0].start_phase == expected_phases[0]);
  TASK_CHECK(events[0].peak_phase == expected_phases[1]);
  TASK_CHECK(events[0].end_phase == expected_phases[2]);
  TASK_CHECK(events[0].peak_value > HIGH_THRESHOLD);
  ebur128_destroy(&st);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_short(st, sin, PULSE_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 4, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);
  TASK_CHECK(events[0].start_phase == expected_phases[0]);
  TASK_CHECK(events[0].peak_phase == expected_phases[1]);
  TASK_CHECK(events[0].end_phase == expected_phases[2]);
  TASK_CHECK(events[0].peak_value > HIGH_THRESHOLD);
  ebur128_destroy(&st);

  st = ebur128_init(1, 48000, EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_true_peak_events_enable(st, HIGH_THRESHOLD,
                                             LOW_THRESHOLD, 4) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_int(st, iin, PULSE_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_finish(st) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_true_peak_events_consume(st, events, 4, &consumed) ==
             EBUR128_SUCCESS);
  TASK_CHECK(consumed == 1);
  TASK_CHECK(events[0].start_phase == expected_phases[0]);
  TASK_CHECK(events[0].peak_phase == expected_phases[1]);
  TASK_CHECK(events[0].end_phase == expected_phases[2]);
  TASK_CHECK(events[0].peak_value > HIGH_THRESHOLD);
  ebur128_destroy(&st);

  return 0;
}

const struct task_case task_cases[] = {
    {"normal", "pulse_interp_only", run_pulse_interp_only},
    {"normal", "same_phase_multichannel", run_same_phase_multichannel},
    {"normal", "hysteresis_band", run_hysteresis_band},
    {"normal", "partial_consume", run_partial_consume},
    {"boundary", "tail_flush", run_tail_flush},
    {"boundary", "repeated_finish", run_repeated_finish},
    {"boundary", "fifo_overflow", run_fifo_overflow},
    {"boundary", "enable_guards", run_enable_guards},
    {"boundary", "quiet_no_events", run_quiet_no_events},
    {"compatibility", "readings_unchanged", run_readings_unchanged},
    {"compatibility", "four_pcm_formats", run_four_pcm_formats},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
