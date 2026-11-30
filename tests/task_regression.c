/* Regression tests for the dialog-gated loudness measurement. */

#include "task_support/check.h"
#include "ebur128/ebur128.h"
#include "ebur128/ebur128_dialog.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define DIALOG_ABS_GATE (-70.0)
#define DIALOG_REL_GATE (-10.0)

static double energy_from_lufs(double lufs) {
  return pow(10.0, (lufs + 0.691) / 10.0);
}

static double lufs_from_energy(double energy) {
  return 10.0 * (log(energy) / log(10.0)) - 0.691;
}

static int lufs_equal(double a, double b, double tolerance) {
  if (isinf(a) || isinf(b)) {
    return a == b;
  }
  return fabs(a - b) <= tolerance;
}

/*
 * Independent reference model: feed the complete programme into a regular
 * EBU R128 measurement, close a 400 ms window at every 100 ms boundary,
 * select windows by dialog coverage and apply the two energy gates. Window
 * loudness is always the momentary loudness of the complete window.
 */
static int reference_measure(unsigned channels,
                             unsigned long rate,
                             unsigned min_percent,
                             const double* pcm,
                             const unsigned char* flags,
                             size_t frames,
                             double* out_lufs,
                             size_t* out_selected,
                             size_t* out_gated) {
  const size_t frames_in_100ms = (size_t) ((rate + 5) / 10);
  const size_t chunks = frames / frames_in_100ms;
  size_t* prefix = NULL;
  double* window_energy = NULL;
  ebur128_state* st = NULL;
  double absolute_gate = energy_from_lufs(DIALOG_ABS_GATE);
  double relative_gate;
  double sum = 0.0;
  size_t above_absolute = 0;
  size_t above_relative = 0;
  size_t selected = 0;
  size_t i;
  size_t m;
  int result = -1;

  prefix = (size_t*) calloc(frames + 1, sizeof(size_t));
  window_energy = (double*) malloc((chunks ? chunks : 1) * sizeof(double));
  st = ebur128_init(channels, rate, EBUR128_MODE_M);
  if (!prefix || !window_energy || !st) {
    goto exit;
  }

  for (i = 0; i < frames; ++i) {
    prefix[i + 1] = prefix[i] + (flags[i] ? 1 : 0);
  }

  for (m = 1; m <= chunks; ++m) {
    if (ebur128_add_frames_double(st, pcm + (m - 1) * frames_in_100ms * channels,
                                 frames_in_100ms)) {
      goto exit;
    }
    if (m >= 4) {
      unsigned long long dialog_frames =
          (unsigned long long) (prefix[m * frames_in_100ms] -
                                prefix[(m - 4) * frames_in_100ms]);
      unsigned long long window_frames = 4ULL * frames_in_100ms;

      if (dialog_frames * 100ULL >=
          (unsigned long long) min_percent * window_frames) {
        double lufs;
        if (ebur128_loudness_momentary(st, &lufs)) {
          goto exit;
        }
        window_energy[selected++] =
            (lufs == -HUGE_VAL) ? 0.0 : energy_from_lufs(lufs);
      }
    }
  }

  for (i = 0; i < selected; ++i) {
    if (window_energy[i] >= absolute_gate) {
      sum += window_energy[i];
      ++above_absolute;
    }
  }
  if (above_absolute) {
    relative_gate = (sum / (double) above_absolute) *
                    pow(10.0, DIALOG_REL_GATE / 10.0);
    sum = 0.0;
    for (i = 0; i < selected; ++i) {
      if (window_energy[i] >= absolute_gate &&
          window_energy[i] >= relative_gate) {
        sum += window_energy[i];
        ++above_relative;
      }
    }
  }

  *out_lufs = above_relative ? lufs_from_energy(sum / (double) above_relative)
                             : -HUGE_VAL;
  *out_selected = selected;
  *out_gated = above_relative;
  result = 0;

exit:
  ebur128_destroy(&st);
  free(prefix);
  free(window_energy);
  return result;
}

static int feed_irregular(ebur128_dialog* state,
                          const double* pcm,
                          const unsigned char* flags,
                          size_t frames,
                          unsigned channels,
                          const size_t* sizes,
                          size_t size_count) {
  size_t consumed = 0;
  size_t index = 0;

  while (consumed < frames) {
    size_t take = sizes[index % size_count];
    if (take == 0) {
      return -1;
    }
    if (take > frames - consumed) {
      take = frames - consumed;
    }
    if (ebur128_dialog_add(state, pcm + consumed * channels, flags + consumed,
                           take)) {
      return -1;
    }
    consumed += take;
    ++index;
  }
  return 0;
}

static int query_state(const ebur128_dialog* state,
                       double* lufs,
                       size_t* selected,
                       size_t* gated) {
  return ebur128_dialog_query(state, lufs, selected, gated);
}

/* One submission of the whole programme versus many irregular submissions. */
static int case_single_vs_chunked(void) {
  enum { CHANNELS = 1, CHUNK = 4800, CHUNKS = 30 };
  const unsigned long rate = 48000;
  const size_t frames = (size_t) CHUNK * CHUNKS;
  static const unsigned char flag_pattern[10] = {1, 0, 1, 1, 0, 0, 1, 1, 1, 0};
  static const size_t chunk_sizes[] = {1, 7, 4791, 4800, 13, 9600, 20000,
                                       3701, 12377, 4096};
  double* pcm = NULL;
  unsigned char* flags = NULL;
  ebur128_dialog* single = NULL;
  ebur128_dialog* chunked = NULL;
  double lufs_single = 0.0;
  double lufs_chunked = 0.0;
  double lufs_reference = 0.0;
  size_t selected_single = 0;
  size_t gated_single = 0;
  size_t selected_chunked = 0;
  size_t gated_chunked = 0;
  size_t selected_reference = 0;
  size_t gated_reference = 0;
  size_t h;
  size_t i;
  int ok = 0;

  pcm = (double*) malloc(frames * sizeof(double));
  flags = (unsigned char*) malloc(frames);
  single = ebur128_dialog_create(CHANNELS, rate, 50);
  chunked = ebur128_dialog_create(CHANNELS, rate, 50);
  TASK_CHECK(pcm && flags && single && chunked);

  for (h = 0; h < CHUNKS; ++h) {
    double amplitude = 0.08 + 0.03 * (double) ((h * 5) % 7);
    for (i = 0; i < CHUNK; ++i) {
      size_t n = h * CHUNK + i;
      pcm[n] = amplitude * sin(2.0 * M_PI * (double) n / 41.0);
      flags[n] = flag_pattern[h % 10];
    }
  }

  TASK_CHECK(ebur128_dialog_add(single, pcm, flags, frames) == 0);
  TASK_CHECK(feed_irregular(chunked, pcm, flags, frames, CHANNELS, chunk_sizes,
                            sizeof(chunk_sizes) / sizeof(chunk_sizes[0])) == 0);

  TASK_CHECK(query_state(single, &lufs_single, &selected_single, &gated_single) ==
              0);
  TASK_CHECK(query_state(chunked, &lufs_chunked, &selected_chunked,
                         &gated_chunked) == 0);

  TASK_CHECK(selected_single > 0 && selected_single == selected_chunked);
  TASK_CHECK(gated_single > 0 && gated_single == gated_chunked);
  TASK_CHECK(lufs_equal(lufs_single, lufs_chunked, 1e-12));

  TASK_CHECK(reference_measure(CHANNELS, rate, 50, pcm, flags, frames,
                               &lufs_reference, &selected_reference,
                               &gated_reference) == 0);
  TASK_CHECK(selected_single == selected_reference);
  TASK_CHECK(gated_single == gated_reference);
  TASK_CHECK(lufs_equal(lufs_single, lufs_reference, 1e-9));

  ok = 1;
  ebur128_dialog_destroy(single);
  ebur128_dialog_destroy(chunked);
  free(pcm);
  free(flags);
  return ok ? 0 : 1;
}

/* Same comparison for stereo at 44.1 kHz. */
static int case_stereo_44100(void) {
  enum { CHANNELS = 2, CHUNK = 4410, CHUNKS = 20 };
  const unsigned long rate = 44100;
  const size_t frames = (size_t) CHUNK * CHUNKS;
  static const unsigned char flag_pattern[8] = {1, 1, 0, 1, 0, 1, 1, 0};
  static const size_t chunk_sizes[] = {3, 4409, 1, 8820, 777, 15000, 2051};
  double* pcm = NULL;
  unsigned char* flags = NULL;
  ebur128_dialog* single = NULL;
  ebur128_dialog* chunked = NULL;
  double lufs_single = 0.0;
  double lufs_chunked = 0.0;
  double lufs_reference = 0.0;
  size_t selected_single = 0;
  size_t gated_single = 0;
  size_t selected_chunked = 0;
  size_t gated_chunked = 0;
  size_t selected_reference = 0;
  size_t gated_reference = 0;
  size_t h;
  size_t i;
  int ok = 0;

  pcm = (double*) malloc(frames * CHANNELS * sizeof(double));
  flags = (unsigned char*) malloc(frames);
  single = ebur128_dialog_create(CHANNELS, rate, 60);
  chunked = ebur128_dialog_create(CHANNELS, rate, 60);
  TASK_CHECK(pcm && flags && single && chunked);

  for (h = 0; h < CHUNKS; ++h) {
    double amplitude = 0.05 + 0.02 * (double) ((h * 3) % 5);
    for (i = 0; i < CHUNK; ++i) {
      size_t n = h * CHUNK + i;
      pcm[n * 2] = amplitude * sin(2.0 * M_PI * (double) n / 53.0);
      pcm[n * 2 + 1] = 0.5 * amplitude * cos(2.0 * M_PI * (double) n / 67.0);
      flags[n] = flag_pattern[h % 8];
    }
  }

  TASK_CHECK(ebur128_dialog_add(single, pcm, flags, frames) == 0);
  TASK_CHECK(feed_irregular(chunked, pcm, flags, frames, CHANNELS, chunk_sizes,
                            sizeof(chunk_sizes) / sizeof(chunk_sizes[0])) == 0);

  TASK_CHECK(query_state(single, &lufs_single, &selected_single, &gated_single) ==
              0);
  TASK_CHECK(query_state(chunked, &lufs_chunked, &selected_chunked,
                         &gated_chunked) == 0);

  TASK_CHECK(selected_single > 0 && selected_single == selected_chunked);
  TASK_CHECK(gated_single > 0 && gated_single == gated_chunked);
  TASK_CHECK(lufs_equal(lufs_single, lufs_chunked, 1e-12));

  TASK_CHECK(reference_measure(CHANNELS, rate, 60, pcm, flags, frames,
                               &lufs_reference, &selected_reference,
                               &gated_reference) == 0);
  TASK_CHECK(selected_single == selected_reference);
  TASK_CHECK(gated_single == gated_reference);
  TASK_CHECK(lufs_equal(lufs_single, lufs_reference, 1e-9));

  ok = 1;
  ebur128_dialog_destroy(single);
  ebur128_dialog_destroy(chunked);
  free(pcm);
  free(flags);
  return ok ? 0 : 1;
}

/*
 * A loud non-dialog interval sits immediately before the dialog part, so the
 * selected window straddles a large level step. The window loudness must be
 * computed from the complete window; deleting the non-dialog frames would
 * make it much quieter.
 */
static int case_level_step_history(void) {
  enum { CHANNELS = 1, CHUNK = 4800, CHUNKS = 4 };
  const unsigned long rate = 48000;
  const size_t frames = (size_t) CHUNK * CHUNKS;
  double* pcm = NULL;
  double* silenced = NULL;
  unsigned char* flags = NULL;
  ebur128_dialog* state = NULL;
  double lufs = 0.0;
  double lufs_reference = 0.0;
  double lufs_silenced = 0.0;
  size_t selected = 0;
  size_t gated = 0;
  size_t selected_reference = 0;
  size_t gated_reference = 0;
  size_t selected_silenced = 0;
  size_t gated_silenced = 0;
  size_t h;
  size_t i;
  int ok = 0;

  pcm = (double*) malloc(frames * sizeof(double));
  silenced = (double*) malloc(frames * sizeof(double));
  flags = (unsigned char*) malloc(frames);
  state = ebur128_dialog_create(CHANNELS, rate, 50);
  TASK_CHECK(pcm && silenced && flags && state);

  for (h = 0; h < CHUNKS; ++h) {
    /* Two loud non-dialog chunks, then two dialog chunks 25 dB quieter. */
    double amplitude = h < 2 ? 0.9 : 0.05;
    unsigned char dialog = h >= 2 ? 1 : 0;
    for (i = 0; i < CHUNK; ++i) {
      size_t n = h * CHUNK + i;
      pcm[n] = amplitude * sin(2.0 * M_PI * (double) n / 37.0);
      silenced[n] = h < 2 ? 0.0 : pcm[n];
      flags[n] = dialog;
    }
  }

  TASK_CHECK(ebur128_dialog_add(state, pcm, flags, frames) == 0);
  TASK_CHECK(query_state(state, &lufs, &selected, &gated) == 0);

  /* Exactly one window closes, with exactly 50% dialog coverage. */
  TASK_CHECK(selected == 1);
  TASK_CHECK(gated == 1);
  TASK_CHECK(isfinite(lufs));

  TASK_CHECK(reference_measure(CHANNELS, rate, 50, pcm, flags, frames,
                               &lufs_reference, &selected_reference,
                               &gated_reference) == 0);
  TASK_CHECK(selected == selected_reference && gated == gated_reference);
  TASK_CHECK(lufs_equal(lufs, lufs_reference, 1e-9));

  /* Removing the loud non-dialog half would give a much lower loudness. */
  TASK_CHECK(reference_measure(CHANNELS, rate, 50, silenced, flags, frames,
                               &lufs_silenced, &selected_silenced,
                               &gated_silenced) == 0);
  TASK_CHECK(selected_silenced == 1);
  TASK_CHECK(lufs - lufs_silenced > 3.0);

  ok = 1;
  ebur128_dialog_destroy(state);
  free(pcm);
  free(silenced);
  free(flags);
  return ok ? 0 : 1;
}

/*
 * One window holds exactly 50.00% dialog frames while the next overlapping
 * window holds one frame less. The boundary comparison must be inclusive.
 */
static int case_coverage_threshold_exact(void) {
  enum { CHANNELS = 1, CHUNK = 4800, CHUNKS = 6 };
  const unsigned long rate = 48000;
  const size_t frames = (size_t) CHUNK * CHUNKS;
  /* Dialog frames per chunk: 4800, 4800, 0, 0, 4799, 0. */
  static const size_t dialog_per_chunk[CHUNKS] = {4800, 4800, 0, 0, 4799, 0};
  double* pcm = NULL;
  unsigned char* flags = NULL;
  ebur128_dialog* state = NULL;
  double lufs = 0.0;
  size_t selected = 0;
  size_t gated = 0;
  size_t h;
  size_t i;
  int ok = 0;

  pcm = (double*) malloc(frames * sizeof(double));
  flags = (unsigned char*) malloc(frames);
  TASK_CHECK(pcm && flags);

  for (h = 0; h < CHUNKS; ++h) {
    for (i = 0; i < CHUNK; ++i) {
      size_t n = h * CHUNK + i;
      pcm[n] = 0.2 * sin(2.0 * M_PI * (double) n / 43.0);
      flags[n] = i < dialog_per_chunk[h] ? 1 : 0;
    }
  }

  state = ebur128_dialog_create(CHANNELS, rate, 50);
  TASK_CHECK(state);
  TASK_CHECK(ebur128_dialog_add(state, pcm, flags, frames) == 0);
  TASK_CHECK(query_state(state, &lufs, &selected, &gated) == 0);
  TASK_CHECK(selected == 1);
  TASK_CHECK(gated == 1);
  {
    double reference_lufs;
    size_t reference_selected;
    size_t reference_gated;
    TASK_CHECK(reference_measure(CHANNELS, rate, 50, pcm, flags, frames,
                                 &reference_lufs, &reference_selected,
                                 &reference_gated) == 0);
    TASK_CHECK(reference_selected == 1);
    TASK_CHECK(lufs_equal(lufs, reference_lufs, 1e-9));
  }
  ebur128_dialog_destroy(state);

  /* One percent higher: the exactly-50% window no longer qualifies. */
  state = ebur128_dialog_create(CHANNELS, rate, 51);
  TASK_CHECK(state);
  TASK_CHECK(ebur128_dialog_add(state, pcm, flags, frames) == 0);
  TASK_CHECK(query_state(state, &lufs, &selected, &gated) == 0);
  TASK_CHECK(selected == 0 && gated == 0);
  TASK_CHECK(isinf(lufs) && lufs < 0);
  ebur128_dialog_destroy(state);

  /* 49%: both the 50% and the one-frame-short window qualify. */
  state = ebur128_dialog_create(CHANNELS, rate, 49);
  TASK_CHECK(state);
  TASK_CHECK(ebur128_dialog_add(state, pcm, flags, frames) == 0);
  TASK_CHECK(query_state(state, &lufs, &selected, &gated) == 0);
  TASK_CHECK(selected == 2);
  ebur128_dialog_destroy(state);

  /* 0% selects every closed window, 100% requires a fully dialog window. */
  state = ebur128_dialog_create(CHANNELS, rate, 0);
  TASK_CHECK(state);
  TASK_CHECK(ebur128_dialog_add(state, pcm, flags, frames) == 0);
  TASK_CHECK(query_state(state, &lufs, &selected, &gated) == 0);
  TASK_CHECK(selected == 3);
  ebur128_dialog_destroy(state);

  state = ebur128_dialog_create(CHANNELS, rate, 100);
  TASK_CHECK(state);
  TASK_CHECK(ebur128_dialog_add(state, pcm, flags, frames) == 0);
  TASK_CHECK(query_state(state, &lufs, &selected, &gated) == 0);
  TASK_CHECK(selected == 0 && isinf(lufs) && lufs < 0);
  ebur128_dialog_destroy(state);

  ok = 1;
  free(pcm);
  free(flags);
  return ok ? 0 : 1;
}

/*
 * Repeated queries interleaved with writes must not restart the filter or
 * finish the measurement early. The incomplete tail never closes a window.
 */
static int case_query_then_continue(void) {
  enum { CHANNELS = 1, CHUNK = 4800, CHUNKS = 15, TAIL = 4000 };
  const unsigned long rate = 48000;
  const size_t program_frames = (size_t) CHUNK * CHUNKS;
  const size_t frames = program_frames + TAIL;
  static const unsigned char flag_pattern[15] = {
      1, 1, 0, 1, 0, 1, 1, 0, 1, 1, 0, 1, 0, 1, 1};
  double* pcm = NULL;
  unsigned char* flags = NULL;
  ebur128_dialog* probed = NULL;
  ebur128_dialog* quiet = NULL;
  double lufs = 0.0;
  double ignored = 0.0;
  double lufs_before_tail = 0.0;
  double lufs_quiet = 0.0;
  double lufs_reference = 0.0;
  size_t selected = 0;
  size_t gated = 0;
  size_t selected_before_tail = 0;
  size_t selected_quiet = 0;
  size_t gated_quiet = 0;
  size_t selected_reference = 0;
  size_t gated_reference = 0;
  size_t previous_selected = 0;
  size_t h;
  size_t i;
  int ok = 0;

  pcm = (double*) malloc(frames * sizeof(double));
  flags = (unsigned char*) malloc(frames);
  probed = ebur128_dialog_create(CHANNELS, rate, 50);
  quiet = ebur128_dialog_create(CHANNELS, rate, 50);
  TASK_CHECK(pcm && flags && probed && quiet);

  for (h = 0; h < CHUNKS; ++h) {
    double amplitude = 0.06 + 0.04 * (double) ((h * 7) % 6);
    for (i = 0; i < CHUNK; ++i) {
      size_t n = h * CHUNK + i;
      pcm[n] = amplitude * sin(2.0 * M_PI * (double) n / 31.0);
      flags[n] = flag_pattern[h];
    }
  }
  for (i = 0; i < TAIL; ++i) {
    size_t n = program_frames + i;
    pcm[n] = 0.15 * sin(2.0 * M_PI * (double) n / 29.0);
    flags[n] = 1;
  }

  for (h = 0; h < CHUNKS; ++h) {
    const size_t pieces[3] = {1000, 2345, CHUNK - 1000 - 2345};
    TASK_CHECK(feed_irregular(probed, pcm + h * CHUNK, flags + h * CHUNK, CHUNK,
                              CHANNELS, pieces, 3) == 0);

    /* Query two different ways before every write, then once after. */
    TASK_CHECK(query_state(probed, &ignored, NULL, NULL) == 0);
    TASK_CHECK(query_state(probed, &lufs, &selected, &gated) == 0);
    TASK_CHECK(selected >= previous_selected);
    previous_selected = selected;
    if (h < 3) {
      TASK_CHECK(selected == 0);
      TASK_CHECK(isinf(lufs) && lufs < 0);
    }
  }

  TASK_CHECK(selected > 0);
  TASK_CHECK(query_state(probed, &lufs_before_tail, &selected_before_tail,
                         &gated) == 0);

  /* The tail is shorter than 400 ms and must not be settled. */
  TASK_CHECK(ebur128_dialog_add(probed, pcm + program_frames,
                                flags + program_frames, TAIL) == 0);
  TASK_CHECK(query_state(probed, &lufs, &selected, &gated) == 0);
  TASK_CHECK(selected == selected_before_tail);
  TASK_CHECK(lufs_equal(lufs, lufs_before_tail, 1e-12));

  /* A run without any intermediate query must end up in the same place. */
  TASK_CHECK(ebur128_dialog_add(quiet, pcm, flags, frames) == 0);
  TASK_CHECK(query_state(quiet, &lufs_quiet, &selected_quiet, &gated_quiet) ==
              0);
  TASK_CHECK(selected_quiet == selected);
  TASK_CHECK(gated_quiet == gated);
  TASK_CHECK(lufs_equal(lufs_quiet, lufs, 1e-12));

  TASK_CHECK(reference_measure(CHANNELS, rate, 50, pcm, flags, frames,
                               &lufs_reference, &selected_reference,
                               &gated_reference) == 0);
  TASK_CHECK(selected == selected_reference);
  TASK_CHECK(gated == gated_reference);
  TASK_CHECK(lufs_equal(lufs, lufs_reference, 1e-9));

  ok = 1;
  ebur128_dialog_destroy(probed);
  ebur128_dialog_destroy(quiet);
  free(pcm);
  free(flags);
  return ok ? 0 : 1;
}

/* An invalid flag anywhere in a block rejects the whole block atomically. */
static int case_invalid_flags_atomic(void) {
  enum { CHANNELS = 1, CHUNK = 4800, CHUNKS = 10 };
  const unsigned long rate = 48000;
  const size_t frames = (size_t) CHUNK * CHUNKS;
  static const unsigned char flag_pattern[10] = {1, 1, 0, 1, 0, 1, 1, 0, 1, 0};
  double* pcm = NULL;
  unsigned char* flags = NULL;
  unsigned char* bad = NULL;
  ebur128_dialog* subject = NULL;
  ebur128_dialog* control = NULL;
  double lufs_subject = 0.0;
  double lufs_control = 0.0;
  double before = 0.0;
  double after = 0.0;
  size_t selected_subject = 0;
  size_t gated_subject = 0;
  size_t selected_control = 0;
  size_t gated_control = 0;
  size_t selected_before = 0;
  size_t selected_after = 0;
  size_t gated_before = 0;
  size_t gated_after = 0;
  size_t h;
  size_t i;
  int ok = 0;

  pcm = (double*) malloc(frames * sizeof(double));
  flags = (unsigned char*) malloc(frames);
  bad = (unsigned char*) malloc(CHUNK);
  subject = ebur128_dialog_create(CHANNELS, rate, 50);
  control = ebur128_dialog_create(CHANNELS, rate, 50);
  TASK_CHECK(pcm && flags && bad && subject && control);

  for (h = 0; h < CHUNKS; ++h) {
    double amplitude = 0.07 + 0.03 * (double) ((h * 3) % 5);
    for (i = 0; i < CHUNK; ++i) {
      size_t n = h * CHUNK + i;
      pcm[n] = amplitude * sin(2.0 * M_PI * (double) n / 47.0);
      flags[n] = flag_pattern[h];
    }
  }

  for (h = 0; h < CHUNKS; ++h) {
    TASK_CHECK(ebur128_dialog_add(control, pcm + h * CHUNK, flags + h * CHUNK,
                                  CHUNK) == 0);

    memcpy(bad, flags + h * CHUNK, CHUNK);
    if (h == 3) {
      /* Rejected in the middle: the whole block must be refused. */
      bad[200] = 2;
      TASK_CHECK(query_state(subject, &before, &selected_before, &gated_before) ==
                  0);
      TASK_CHECK(ebur128_dialog_add(subject, pcm + h * CHUNK, bad, CHUNK) ==
                 -1);
      TASK_CHECK(query_state(subject, &after, &selected_after, &gated_after) ==
                  0);
      TASK_CHECK(selected_after == selected_before);
      TASK_CHECK(gated_after == gated_before);
      TASK_CHECK(lufs_equal(after, before, 1e-12));

      /* A different invalid code in the last frame is refused as well. */
      bad[200] = 0;
      bad[CHUNK - 1] = 255;
      TASK_CHECK(ebur128_dialog_add(subject, pcm + h * CHUNK, bad, CHUNK) ==
                 -1);
      bad[CHUNK - 1] = flags[h * CHUNK + CHUNK - 1];
    }
    TASK_CHECK(ebur128_dialog_add(subject, pcm + h * CHUNK, flags + h * CHUNK,
                                  CHUNK) == 0);
  }

  TASK_CHECK(query_state(subject, &lufs_subject, &selected_subject,
                         &gated_subject) == 0);
  TASK_CHECK(query_state(control, &lufs_control, &selected_control,
                         &gated_control) == 0);
  TASK_CHECK(selected_subject == selected_control);
  TASK_CHECK(gated_subject == gated_control);
  TASK_CHECK(lufs_equal(lufs_subject, lufs_control, 1e-12));

  /* Invalid argument handling. */
  TASK_CHECK(ebur128_dialog_add(subject, pcm, NULL, CHUNK) == -1);
  TASK_CHECK(ebur128_dialog_add(subject, NULL, flags, CHUNK) == -1);
  TASK_CHECK(ebur128_dialog_add(subject, NULL, NULL, 0) == 0);
  TASK_CHECK(ebur128_dialog_add(NULL, pcm, flags, CHUNK) == -1);
  TASK_CHECK(ebur128_dialog_query(NULL, &lufs_subject, &selected_subject,
                                  &gated_subject) == -1);

  TASK_CHECK(ebur128_dialog_create(0, rate, 50) == NULL);
  TASK_CHECK(ebur128_dialog_create(3, rate, 50) == NULL);
  TASK_CHECK(ebur128_dialog_create(CHANNELS, 22050, 50) == NULL);
  TASK_CHECK(ebur128_dialog_create(CHANNELS, 96000, 50) == NULL);
  TASK_CHECK(ebur128_dialog_create(CHANNELS, rate, 101) == NULL);
  {
    ebur128_dialog* one = ebur128_dialog_create(1, 44100, 0);
    ebur128_dialog* two = ebur128_dialog_create(2, 48000, 100);
    TASK_CHECK(one && two);
    /* Empty measurement: successful query with negative infinity. */
    TASK_CHECK(query_state(one, &lufs_subject, &selected_subject,
                           &gated_subject) == 0);
    TASK_CHECK(selected_subject == 0 && gated_subject == 0);
    TASK_CHECK(isinf(lufs_subject) && lufs_subject < 0);
    ebur128_dialog_destroy(one);
    ebur128_dialog_destroy(two);
  }
  ebur128_dialog_destroy(NULL);

  ok = 1;
  ebur128_dialog_destroy(subject);
  ebur128_dialog_destroy(control);
  free(pcm);
  free(flags);
  free(bad);
  return ok ? 0 : 1;
}

/* Absolute and relative energy gates drop selected windows. */
static int case_energy_gates(void) {
  enum { CHANNELS = 1, CHUNK = 4800, CHUNKS = 12 };
  const unsigned long rate = 48000;
  const size_t frames = (size_t) CHUNK * CHUNKS;
  double* pcm = NULL;
  unsigned char* flags = NULL;
  ebur128_dialog* state = NULL;
  double lufs = 0.0;
  double lufs_reference = 0.0;
  size_t selected = 0;
  size_t gated = 0;
  size_t selected_reference = 0;
  size_t gated_reference = 0;
  size_t h;
  size_t i;
  int ok = 0;

  pcm = (double*) malloc(frames * sizeof(double));
  flags = (unsigned char*) malloc(frames);
  state = ebur128_dialog_create(CHANNELS, rate, 50);
  TASK_CHECK(pcm && flags && state);

  for (h = 0; h < CHUNKS; ++h) {
    /* Loud, then 20 LU quieter, then far below the absolute gate. */
    double amplitude = h < 4 ? 0.3 : h < 8 ? 0.03 : 1e-7;
    for (i = 0; i < CHUNK; ++i) {
      size_t n = h * CHUNK + i;
      pcm[n] = amplitude * sin(2.0 * M_PI * (double) n / 59.0);
      flags[n] = 1;
    }
  }

  TASK_CHECK(ebur128_dialog_add(state, pcm, flags, frames) == 0);
  TASK_CHECK(query_state(state, &lufs, &selected, &gated) == 0);
  TASK_CHECK(selected == 9);
  TASK_CHECK(gated > 0 && gated < selected);
  TASK_CHECK(isfinite(lufs));

  TASK_CHECK(reference_measure(CHANNELS, rate, 50, pcm, flags, frames,
                               &lufs_reference, &selected_reference,
                               &gated_reference) == 0);
  TASK_CHECK(selected == selected_reference);
  TASK_CHECK(gated == gated_reference);
  TASK_CHECK(lufs_equal(lufs, lufs_reference, 1e-9));

  ok = 1;
  ebur128_dialog_destroy(state);
  free(pcm);
  free(flags);
  return ok ? 0 : 1;
}

const struct task_case task_cases[] = {
    {"DialogGate", "single_vs_chunked", case_single_vs_chunked},
    {"DialogGate", "stereo_44100", case_stereo_44100},
    {"DialogGate", "level_step_history", case_level_step_history},
    {"DialogGate", "coverage_threshold_exact", case_coverage_threshold_exact},
    {"DialogGate", "query_then_continue", case_query_then_continue},
    {"DialogGate", "invalid_flags_atomic", case_invalid_flags_atomic},
    {"DialogGate", "energy_gates", case_energy_gates},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
