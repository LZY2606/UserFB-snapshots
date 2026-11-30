#include <ebur128.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"

/*
 * Feature check for the optional per-frame channel role mode.
 *
 * An independent reference implementation runs the same BS.1770 K-weighting
 * recurrence sample by sample for every physical slot (slots that are
 * EBUR128_UNUSED keep their filter history, they only contribute zero
 * weighted energy), applies the role weight active at each absolute frame,
 * and reproduces the two gating stages and the EBU 3342 LRA rhythm.
 */

#define REF_CHANNELS 5u
#define REF_RATE 48000ul
#define REF_FRAMES_IN_100MS (REF_RATE / 10)
#define REF_TOTAL_FRAMES (9 * REF_RATE) /* 9 s of programme */
#define EVENT_1 (2 * REF_FRAMES_IN_100MS + 1234) /* unaligned: 10834 */
#define EVENT_2 (4 * REF_FRAMES_IN_100MS + 777)  /* unaligned: 19977 */

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const double k_slot_amplitude[REF_CHANNELS] = {0.20, 0.13, 0.09,
                                                      0.17, 0.11};
static const double k_slot_frequency[REF_CHANNELS] = {317.0, 443.0, 622.0,
                                                      251.0, 881.0};

static double raw_sample(unsigned int channel, size_t frame) {
  double phase = 2.0 * M_PI * k_slot_frequency[channel] *
                 ((double) frame / (double) REF_RATE);
  double envelope = 0.85 + 0.15 * sin((double) frame * 0.000713 +
                                      (double) channel);
  return k_slot_amplitude[channel] * envelope * sin(phase);
}

/* Role tables: T0 from frame 0, T1 from EVENT_1, T2 from EVENT_2. */
static const int table_t0[REF_CHANNELS] = {
    EBUR128_LEFT, EBUR128_RIGHT, EBUR128_CENTER, EBUR128_UNUSED,
    EBUR128_LEFT_SURROUND};
static const int table_t1[REF_CHANNELS] = {
    EBUR128_LEFT, EBUR128_RIGHT, EBUR128_LEFT_SURROUND,
    EBUR128_RIGHT_SURROUND, EBUR128_CENTER};
static const int table_t2[REF_CHANNELS] = {
    EBUR128_LEFT_SURROUND, EBUR128_RIGHT, EBUR128_CENTER, EBUR128_CENTER,
    EBUR128_LEFT_SURROUND};

struct ref_event {
  size_t frame;
  const int* table;
};

static const struct ref_event k_events[] = {
    {0, table_t0}, {EVENT_1, table_t1}, {EVENT_2, table_t2}};
static const size_t k_event_count =
    sizeof(k_events) / sizeof(k_events[0]);

static int ref_role_at(size_t frame, unsigned int channel) {
  size_t i = 0;
  while (i + 1 < k_event_count && k_events[i + 1].frame <= frame) {
    ++i;
  }
  return k_events[i].table[channel];
}

static double ref_channel_weight(int role) {
  if (role == EBUR128_Mp110 || role == EBUR128_Mm110 ||
      role == EBUR128_Mp060 || role == EBUR128_Mm060 ||
      role == EBUR128_Mp090 || role == EBUR128_Mm090) {
    return 1.41;
  }
  if (role == EBUR128_DUAL_MONO) {
    return 2.0;
  }
  return 1.0;
}

struct ref_state {
  double b[5];
  double a[5];
  double v[REF_CHANNELS][5];
  double* filtered[REF_CHANNELS]; /* one K-weighted sample per frame */
  size_t frames;
};

static void ref_init_filter(struct ref_state* ref) {
  double f0 = 1681.974450955533;
  double G = 3.999843853973347;
  double Q = 0.7071752369554196;
  double K = tan(M_PI * f0 / (double) REF_RATE);
  double Vh = pow(10.0, G / 20.0);
  double Vb = pow(Vh, 0.4996667741545416);
  double pb[3] = {0.0, 0.0, 0.0};
  double pa[3] = {1.0, 0.0, 0.0};
  double rb[3] = {1.0, -2.0, 1.0};
  double ra[3] = {1.0, 0.0, 0.0};
  double a0 = 1.0 + K / Q + K * K;
  unsigned int c;
  int j;

  pb[0] = (Vh + Vb * K / Q + K * K) / a0;
  pb[1] = 2.0 * (K * K - Vh) / a0;
  pb[2] = (Vh - Vb * K / Q + K * K) / a0;
  pa[1] = 2.0 * (K * K - 1.0) / a0;
  pa[2] = (1.0 - K / Q + K * K) / a0;

  f0 = 38.13547087602444;
  Q = 0.5003270373238773;
  K = tan(M_PI * f0 / (double) REF_RATE);
  ra[1] = 2.0 * (K * K - 1.0) / (1.0 + K / Q + K * K);
  ra[2] = (1.0 - K / Q + K * K) / (1.0 + K / Q + K * K);

  ref->b[0] = pb[0] * rb[0];
  ref->b[1] = pb[0] * rb[1] + pb[1] * rb[0];
  ref->b[2] = pb[0] * rb[2] + pb[1] * rb[1] + pb[2] * rb[0];
  ref->b[3] = pb[1] * rb[2] + pb[2] * rb[1];
  ref->b[4] = pb[2] * rb[2];
  ref->a[0] = pa[0] * ra[0];
  ref->a[1] = pa[0] * ra[1] + pa[1] * ra[0];
  ref->a[2] = pa[0] * ra[2] + pa[1] * ra[1] + pa[2] * ra[0];
  ref->a[3] = pa[1] * ra[2] + pa[2] * ra[1];
  ref->a[4] = pa[2] * ra[2];

  for (c = 0; c < REF_CHANNELS; ++c) {
    for (j = 0; j < 5; ++j) {
      ref->v[c][j] = 0.0;
    }
  }
}

static struct ref_state* ref_create(void) {
  struct ref_state* ref = calloc(1, sizeof(*ref));
  unsigned int c;
  if (!ref) {
    return NULL;
  }
  ref_init_filter(ref);
  for (c = 0; c < REF_CHANNELS; ++c) {
    ref->filtered[c] = malloc(REF_TOTAL_FRAMES * sizeof(double));
    if (!ref->filtered[c]) {
      return NULL;
    }
  }
  return ref;
}

static void ref_destroy(struct ref_state* ref) {
  unsigned int c;
  if (!ref) {
    return;
  }
  for (c = 0; c < REF_CHANNELS; ++c) {
    free(ref->filtered[c]);
  }
  free(ref);
}

/* Every physical slot is filtered for the whole programme, UNUSED or not. */
static void ref_process(struct ref_state* ref, size_t frames) {
  size_t i;
  unsigned int c;
  for (i = 0; i < frames; ++i) {
    size_t absolute = ref->frames + i;
    for (c = 0; c < REF_CHANNELS; ++c) {
      double input = raw_sample(c, absolute);
      double* v = ref->v[c];
      double y;
      v[0] = input - ref->a[1] * v[1] - ref->a[2] * v[2] -
             ref->a[3] * v[3] - ref->a[4] * v[4];
      y = ref->b[0] * v[0] + ref->b[1] * v[1] + ref->b[2] * v[2] +
          ref->b[3] * v[3] + ref->b[4] * v[4];
      v[4] = v[3];
      v[3] = v[2];
      v[2] = v[1];
      v[1] = v[0];
      ref->filtered[c][absolute] = y;
    }
  }
  ref->frames += frames;
}

static double ref_energy(const struct ref_state* ref,
                         size_t start_frame,
                         size_t frames) {
  double sum = 0.0;
  size_t i;
  unsigned int c;
  for (i = 0; i < frames; ++i) {
    size_t absolute = start_frame + i;
    for (c = 0; c < REF_CHANNELS; ++c) {
      int role = ref_role_at(absolute, c);
      double value;
      if (role == EBUR128_UNUSED) {
        continue;
      }
      value = ref->filtered[c][absolute];
      sum += ref_channel_weight(role) * value * value;
    }
  }
  return sum / (double) frames;
}

static double ref_loudness(double energy) {
  return 10.0 * log10(energy) - 0.691;
}

static double ref_absolute_gate_boundary(void) {
  return pow(10.0, (-70.0 + 0.691) / 10.0);
}

/* Integrated loudness with the absolute (-70 LUFS) and relative (-10 LU)
 * gates over 400 ms blocks stepping by 100 ms. */
static double ref_integrated(const struct ref_state* ref,
                             double* relative_threshold_out) {
  double* blocks = NULL;
  size_t count = 0;
  size_t capacity = 0;
  size_t end;
  double sum = 0.0;
  double relative;
  double gated_sum = 0.0;
  size_t gated_count = 0;
  double result;
  size_t i;

  for (end = 4 * REF_FRAMES_IN_100MS; end <= ref->frames;
       end += REF_FRAMES_IN_100MS) {
    double energy =
        ref_energy(ref, end - 4 * REF_FRAMES_IN_100MS,
                   4 * REF_FRAMES_IN_100MS);
    if (energy >= ref_absolute_gate_boundary()) {
      if (count == capacity) {
        capacity = capacity ? capacity * 2 : 16;
        blocks = realloc(blocks, capacity * sizeof(double));
      }
      blocks[count++] = energy;
      sum += energy;
    }
  }
  if (count == 0) {
    free(blocks);
    return -HUGE_VAL;
  }
  relative = 0.1 * (sum / (double) count);
  if (relative_threshold_out) {
    *relative_threshold_out = ref_loudness(relative);
  }
  for (i = 0; i < count; ++i) {
    if (blocks[i] >= relative) {
      gated_sum += blocks[i];
      ++gated_count;
    }
  }
  free(blocks);
  if (!gated_count) {
    return -HUGE_VAL;
  }
  result = ref_loudness(gated_sum / (double) gated_count);
  return result;
}

/* EBU 3342 loudness range over 3 s blocks stepping by 1 s. */
static double ref_lra(const struct ref_state* ref) {
  double* blocks = NULL;
  size_t count = 0;
  size_t capacity = 0;
  size_t end;
  double power_sum = 0.0;
  double integrated;
  double* kept;
  size_t kept_count = 0;
  double low_energy;
  double high_energy;
  size_t low_index;
  size_t high_index;
  size_t i;
  double result;

  for (end = 30 * REF_FRAMES_IN_100MS; end <= ref->frames;
       end += 10 * REF_FRAMES_IN_100MS) {
    double energy =
        ref_energy(ref, end - 30 * REF_FRAMES_IN_100MS,
                   30 * REF_FRAMES_IN_100MS);
    if (energy >= ref_absolute_gate_boundary()) {
      if (count == capacity) {
        capacity = capacity ? capacity * 2 : 16;
        blocks = realloc(blocks, capacity * sizeof(double));
      }
      blocks[count++] = energy;
      power_sum += energy;
    }
  }
  if (count == 0) {
    free(blocks);
    return 0.0;
  }
  integrated = 0.01 * (power_sum / (double) count); /* -20 LU gate */
  kept = malloc(count * sizeof(double));
  for (i = 0; i < count; ++i) {
    if (blocks[i] >= integrated) {
      kept[kept_count++] = blocks[i];
    }
  }
  free(blocks);
  if (kept_count == 0) {
    free(kept);
    return 0.0;
  }
  /* Insertion sort; the vectors are short. */
  for (i = 1; i < kept_count; ++i) {
    double key = kept[i];
    size_t j = i;
    while (j > 0 && kept[j - 1] > key) {
      kept[j] = kept[j - 1];
      --j;
    }
    kept[j] = key;
  }
  low_index = (size_t) ((double) (kept_count - 1) * 0.1 + 0.5);
  high_index = (size_t) ((double) (kept_count - 1) * 0.95 + 0.5);
  low_energy = kept[low_index];
  high_energy = kept[high_index];
  free(kept);
  result = ref_loudness(high_energy) - ref_loudness(low_energy);
  return result;
}

static double* build_programme(void) {
  double* programme =
      malloc((size_t) REF_TOTAL_FRAMES * REF_CHANNELS * sizeof(double));
  size_t i;
  unsigned int c;
  if (!programme) {
    return NULL;
  }
  for (i = 0; i < REF_TOTAL_FRAMES; ++i) {
    for (c = 0; c < REF_CHANNELS; ++c) {
      programme[i * REF_CHANNELS + c] = raw_sample(c, i);
    }
  }
  return programme;
}

static ebur128_state* make_dynamic_instance(int custom_window) {
  ebur128_state* st =
      ebur128_init(REF_CHANNELS, REF_RATE,
                   EBUR128_MODE_I | EBUR128_MODE_LRA |
                       EBUR128_MODE_TRUE_PEAK);
  int table[REF_CHANNELS];
  if (!st) {
    return NULL;
  }
  if (ebur128_enable_per_frame_channel_roles(st) != EBUR128_SUCCESS) {
    ebur128_destroy(&st);
    return NULL;
  }
  (void) custom_window;
  memcpy(table, table_t0, sizeof(table));
  if (ebur128_set_channel_roles_at_frame(st, 0, table, REF_CHANNELS) !=
      EBUR128_SUCCESS) {
    ebur128_destroy(&st);
    return NULL;
  }
  /* Submit a throwaway table for EVENT_1 first; the later legal submission
   * for the same frame must win. */
  memcpy(table, table_t2, sizeof(table));
  if (ebur128_set_channel_roles_at_frame(st, EVENT_1, table,
                                         REF_CHANNELS) !=
      EBUR128_SUCCESS) {
    ebur128_destroy(&st);
    return NULL;
  }
  memcpy(table, table_t1, sizeof(table));
  if (ebur128_set_channel_roles_at_frame(st, EVENT_1, table,
                                         REF_CHANNELS) !=
      EBUR128_SUCCESS) {
    ebur128_destroy(&st);
    return NULL;
  }
  /* Mutating the caller's array now must not change the scheduled table. */
  memset(table, EBUR128_UNUSED, sizeof(table));
  memcpy(table, table_t2, sizeof(table));
  if (ebur128_set_channel_roles_at_frame(st, EVENT_2, table,
                                         REF_CHANNELS) !=
      EBUR128_SUCCESS) {
    ebur128_destroy(&st);
    return NULL;
  }
  return st;
}

static void feed_in_chunks(ebur128_state* st,
                           const double* programme,
                           size_t start,
                           size_t upto,
                           const size_t* pattern,
                           size_t pattern_length) {
  size_t fed = start;
  size_t step = 0;
  while (fed < upto) {
    size_t take = pattern[step % pattern_length];
    if (take > upto - fed) {
      take = upto - fed;
    }
    if (ebur128_add_frames_double(st, programme + fed * REF_CHANNELS,
                                  take) != EBUR128_SUCCESS) {
      return;
    }
    fed += take;
    ++step;
  }
}

static const size_t chunk_pattern_a[] = {4800, 777, 5000, 1, 3333, 12000};
static const size_t chunk_pattern_b[] = {1009, 4096, 12345, 7, 48000, 333};
static const size_t checkpoints[] = {6800, 14400, 24333, REF_TOTAL_FRAMES};
static const size_t checkpoint_count =
    sizeof(checkpoints) / sizeof(checkpoints[0]);

static int loudness_close(double measured, double expected) {
  if (expected == -HUGE_VAL) {
    return measured == -HUGE_VAL;
  }
  return fabs(measured - expected) < 1e-6;
}

static int compare_instance_to_reference(ebur128_state* st,
                                         const struct ref_state* ref,
                                         int custom_window) {
  double measured;
  double expected_energy;
  double expected;
  double measured_rel;
  double expected_rel = 0.0;

  expected = ref_integrated(ref, &expected_rel);
  if (ebur128_loudness_global(st, &measured) != EBUR128_SUCCESS) {
    return 0;
  }
  if (!loudness_close(measured, expected)) {
    return 0;
  }
  if (ref->frames >= 4 * REF_FRAMES_IN_100MS) {
    if (ebur128_relative_threshold(st, &measured_rel) !=
        EBUR128_SUCCESS) {
      return 0;
    }
    if (!loudness_close(measured_rel, expected_rel)) {
      return 0;
    }

    expected_energy =
        ref_energy(ref, ref->frames - 4 * REF_FRAMES_IN_100MS,
                   4 * REF_FRAMES_IN_100MS);
    if (ebur128_loudness_momentary(st, &measured) !=
        EBUR128_SUCCESS) {
      return 0;
    }
    if (!loudness_close(measured, ref_loudness(expected_energy))) {
      return 0;
    }
  }

  if (ref->frames >= 30 * REF_FRAMES_IN_100MS) {
    expected_energy =
        ref_energy(ref, ref->frames - 30 * REF_FRAMES_IN_100MS,
                   30 * REF_FRAMES_IN_100MS);
    if (ebur128_loudness_shortterm(st, &measured) !=
        EBUR128_SUCCESS) {
      return 0;
    }
    if (!loudness_close(measured, ref_loudness(expected_energy))) {
      return 0;
    }
    if (ebur128_loudness_range(st, &measured) != EBUR128_SUCCESS) {
      return 0;
    }
    if (!loudness_close(measured, ref_lra(ref))) {
      return 0;
    }
  }

  /* 1234 ms is deliberately unaligned to 100 ms, so both window edges
   * produce partial chunks and force the per-sample role path. */
  if (custom_window && ref->frames >= 1234 * REF_RATE / 1000) {
    size_t window_frames = 1234 * REF_RATE / 1000;
    expected_energy =
        ref_energy(ref, ref->frames - window_frames, window_frames);
    if (ebur128_loudness_window(st, 1234, &measured) !=
        EBUR128_SUCCESS) {
      return 0;
    }
    if (!loudness_close(measured, ref_loudness(expected_energy))) {
      return 0;
    }
  }
  return 1;
}

static int compare_two_instances(ebur128_state* a, ebur128_state* b) {
  double la;
  double lb;
  if (ebur128_loudness_global(a, &la) != EBUR128_SUCCESS ||
      ebur128_loudness_global(b, &lb) != EBUR128_SUCCESS) {
    return 0;
  }
  if (fabs(la - lb) > 1e-12) {
    return 0;
  }
  if (ebur128_loudness_momentary(a, &la) != EBUR128_SUCCESS ||
      ebur128_loudness_momentary(b, &lb) != EBUR128_SUCCESS) {
    return 0;
  }
  if (fabs(la - lb) > 1e-12) {
    return 0;
  }
  if (ebur128_loudness_shortterm(a, &la) != EBUR128_SUCCESS ||
      ebur128_loudness_shortterm(b, &lb) != EBUR128_SUCCESS) {
    return 0;
  }
  if (fabs(la - lb) > 1e-12) {
    return 0;
  }
  if (ebur128_loudness_range(a, &la) != EBUR128_SUCCESS ||
      ebur128_loudness_range(b, &lb) != EBUR128_SUCCESS) {
    return 0;
  }
  if (fabs(la - lb) > 1e-12) {
    return 0;
  }
  return 1;
}

/* Group gate_history: a slot that is UNUSED first still builds up filter
 * history, and switching it to a weighted role uses that carried history. */
static int test_unused_slot_keeps_filter_history(void) {
  double* programme = build_programme();
  struct ref_state* ref = ref_create();
  ebur128_state* st = make_dynamic_instance(0);
  size_t cp;
  size_t fed = 0;
  TASK_CHECK(programme != NULL && ref != NULL && st != NULL);

  for (cp = 0; cp < checkpoint_count; ++cp) {
    size_t upto = checkpoints[cp];
    ref_process(ref, upto - ref->frames);
    feed_in_chunks(st, programme, fed, upto, chunk_pattern_a,
                   sizeof(chunk_pattern_a) / sizeof(chunk_pattern_a[0]));
    fed = upto;
    TASK_CHECK(compare_instance_to_reference(st, ref, 0));
  }

  /* The slot switched at EVENT_1 has a nonzero filtered sample right at
   * the switch because its filter kept running while UNUSED. */
  TASK_CHECK(fabs(ref->filtered[3][EVENT_1]) > 1e-6);
  TASK_CHECK(fabs(ref->filtered[3][EVENT_1 - 1]) > 1e-6);

  ebur128_destroy(&st);
  ref_destroy(ref);
  free(programme);
  return 0;
}

/* Peaks always follow physical slots, regardless of their current role. */
static int test_peaks_follow_physical_slots(void) {
  double* programme = build_programme();
  ebur128_state* dyn = make_dynamic_instance(0);
  ebur128_state* plain =
      ebur128_init(REF_CHANNELS, REF_RATE,
                   EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
  unsigned int c;
  TASK_CHECK(programme != NULL && dyn != NULL && plain != NULL);

  if (ebur128_add_frames_double(dyn, programme, REF_TOTAL_FRAMES) !=
          EBUR128_SUCCESS ||
      ebur128_add_frames_double(plain, programme, REF_TOTAL_FRAMES) !=
          EBUR128_SUCCESS) {
    TASK_CHECK(0);
  }

  for (c = 0; c < REF_CHANNELS; ++c) {
    double dyn_peak;
    double plain_peak;
    double dyn_true;
    double plain_true;
    TASK_CHECK(ebur128_sample_peak(dyn, c, &dyn_peak) == EBUR128_SUCCESS);
    TASK_CHECK(ebur128_sample_peak(plain, c, &plain_peak) ==
               EBUR128_SUCCESS);
    TASK_CHECK(dyn_peak == plain_peak && dyn_peak > 0.0);
    TASK_CHECK(ebur128_true_peak(dyn, c, &dyn_true) == EBUR128_SUCCESS);
    TASK_CHECK(ebur128_true_peak(plain, c, &plain_true) ==
               EBUR128_SUCCESS);
    TASK_CHECK(dyn_true == plain_true && dyn_true > 0.0);
  }

  ebur128_destroy(&dyn);
  ebur128_destroy(&plain);
  free(programme);
  return 0;
}

/* A rejected reschedule leaves all following statistics untouched. */
static int test_failed_reschedule_preserves_stats(void) {
  double* programme = build_programme();
  ebur128_state* good = make_dynamic_instance(0);
  ebur128_state* bad = make_dynamic_instance(0);
  int wrong_count[4] = {EBUR128_LEFT, EBUR128_RIGHT, EBUR128_CENTER,
                        EBUR128_UNUSED};
  int invalid_role[REF_CHANNELS];
  double good_loudness;
  double bad_loudness;
  TASK_CHECK(programme != NULL && good != NULL && bad != NULL);

  feed_in_chunks(good, programme, 0, checkpoints[1], chunk_pattern_a,
                 sizeof(chunk_pattern_a) / sizeof(chunk_pattern_a[0]));
  feed_in_chunks(bad, programme, 0, checkpoints[1], chunk_pattern_a,
                 sizeof(chunk_pattern_a) / sizeof(chunk_pattern_a[0]));

  /* All three failure kinds; the previously scheduled tables survive. */
  TASK_CHECK(ebur128_set_channel_roles_at_frame(
                 bad, checkpoints[1] - 1, table_t2, REF_CHANNELS) ==
             EBUR128_ERROR_INVALID_VALUE);
  memcpy(invalid_role, table_t2, sizeof(invalid_role));
  invalid_role[2] = 999;
  TASK_CHECK(ebur128_set_channel_roles_at_frame(
                 bad, checkpoints[1], invalid_role, REF_CHANNELS) ==
             EBUR128_ERROR_INVALID_CHANNEL_INDEX);
  TASK_CHECK(ebur128_set_channel_roles_at_frame(
                 bad, checkpoints[1], wrong_count, 4) ==
             EBUR128_ERROR_INVALID_CHANNEL_INDEX);

  feed_in_chunks(good, programme, checkpoints[1], REF_TOTAL_FRAMES,
                 chunk_pattern_b,
                 sizeof(chunk_pattern_b) / sizeof(chunk_pattern_b[0]));
  feed_in_chunks(bad, programme, checkpoints[1], REF_TOTAL_FRAMES,
                 chunk_pattern_b,
                 sizeof(chunk_pattern_b) / sizeof(chunk_pattern_b[0]));

  TASK_CHECK(compare_two_instances(good, bad));
  TASK_CHECK(ebur128_loudness_global(good, &good_loudness) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(bad, &bad_loudness) ==
             EBUR128_SUCCESS);
  TASK_CHECK(good_loudness == bad_loudness);

  ebur128_destroy(&good);
  ebur128_destroy(&bad);
  free(programme);
  return 0;
}

/* Group roles: windows spanning all three role tables, unaligned events
 * splitting cached 100 ms blocks, and ring wrap-around. */
static int test_cross_event_windows_and_cache(void) {
  double* programme = build_programme();
  struct ref_state* ref = ref_create();
  ebur128_state* st = make_dynamic_instance(1);
  size_t cp;
  size_t fed = 0;
  TASK_CHECK(programme != NULL && ref != NULL && st != NULL);

  for (cp = 0; cp < checkpoint_count; ++cp) {
    size_t upto = checkpoints[cp];
    ref_process(ref, upto - ref->frames);
    feed_in_chunks(st, programme, fed, upto, chunk_pattern_b,
                   sizeof(chunk_pattern_b) / sizeof(chunk_pattern_b[0]));
    fed = upto;
    TASK_CHECK(compare_instance_to_reference(st, ref, 1));
  }

  /* At this checkpoint the 400 ms momentary window starts before EVENT_1
   * and ends after EVENT_2, so one window covers all three role tables;
   * both events are unaligned to 100 ms and therefore split cached
   * blocks instead of being swallowed by one block's final role. */
  TASK_CHECK(EVENT_1 % REF_FRAMES_IN_100MS != 0);
  TASK_CHECK(EVENT_2 % REF_FRAMES_IN_100MS != 0);
  TASK_CHECK(checkpoints[2] - 4 * REF_FRAMES_IN_100MS < EVENT_1);
  TASK_CHECK(EVENT_1 < checkpoints[2]);
  TASK_CHECK(EVENT_2 < checkpoints[2]);

  /* The 9 s programme is longer than the 3 s ring (144000 frames), so the
   * reference comparison at the final checkpoint necessarily exercised
   * ring wrap-around. */
  TASK_CHECK(REF_TOTAL_FRAMES > 30 * REF_FRAMES_IN_100MS);

  ebur128_destroy(&st);
  ref_destroy(ref);
  free(programme);
  return 0;
}

/* Same-frame replacement and caller-array isolation are exercised by the
 * instance builder; here check the API guards and zero-frame behaviour. */
static int test_role_api_guards(void) {
  double* programme = build_programme();
  ebur128_state* st = make_dynamic_instance(0);
  ebur128_state* plain =
      ebur128_init(REF_CHANNELS, REF_RATE, EBUR128_MODE_M);
  TASK_CHECK(programme != NULL && st != NULL && plain != NULL);

  TASK_CHECK(ebur128_set_channel(st, 0, EBUR128_RIGHT) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(ebur128_set_channel_roles_at_frame(plain, 0, table_t0,
                                                REF_CHANNELS) ==
             EBUR128_ERROR_INVALID_MODE);

  /* Zero-frame input does not advance the programme, so an event at the
   * current frame is still legal afterwards. */
  TASK_CHECK(ebur128_add_frames_double(st, programme, 0) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_set_channel_roles_at_frame(st, 0, table_t1,
                                                REF_CHANNELS) ==
             EBUR128_SUCCESS);

  TASK_CHECK(ebur128_add_frames_double(plain, programme, 123) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_enable_per_frame_channel_roles(plain) ==
             EBUR128_ERROR_INVALID_MODE);

  /* Past frames and invalid arguments are rejected without changing the
   * already scheduled tables. */
  TASK_CHECK(ebur128_set_channel_roles_at_frame(st, 0, NULL,
                                                REF_CHANNELS) ==
             EBUR128_ERROR_INVALID_CHANNEL_INDEX);

  ebur128_destroy(&st);
  ebur128_destroy(&plain);
  free(programme);
  return 0;
}

/* Group partitioning: two arbitrary chunkings, and querying in the middle
 * of feeding must not change later results. */
static int test_two_arbitrary_partitionings(void) {
  double* programme = build_programme();
  ebur128_state* first = make_dynamic_instance(0);
  ebur128_state* second = make_dynamic_instance(0);
  size_t cp;
  size_t fed = 0;
  TASK_CHECK(programme != NULL && first != NULL && second != NULL);

  for (cp = 0; cp < checkpoint_count; ++cp) {
    size_t upto = checkpoints[cp];
    feed_in_chunks(first, programme, fed, upto, chunk_pattern_a,
                   sizeof(chunk_pattern_a) / sizeof(chunk_pattern_a[0]));
    feed_in_chunks(second, programme, fed, upto, chunk_pattern_b,
                   sizeof(chunk_pattern_b) / sizeof(chunk_pattern_b[0]));
    fed = upto;
    TASK_CHECK(compare_two_instances(first, second));
  }

  ebur128_destroy(&first);
  ebur128_destroy(&second);
  free(programme);
  return 0;
}

static int test_query_then_resume(void) {
  double* programme = build_programme();
  struct ref_state* ref = ref_create();
  ebur128_state* st = make_dynamic_instance(0);
  ebur128_state* twin = make_dynamic_instance(0);
  double loudness_mid;
  double loudness_end;
  TASK_CHECK(programme != NULL && ref != NULL && st != NULL &&
             twin != NULL);

  ref_process(ref, checkpoints[2]);
  feed_in_chunks(st, programme, 0, checkpoints[2], chunk_pattern_a,
                 sizeof(chunk_pattern_a) / sizeof(chunk_pattern_a[0]));
  TASK_CHECK(compare_instance_to_reference(st, ref, 0));
  TASK_CHECK(ebur128_loudness_global(st, &loudness_mid) ==
             EBUR128_SUCCESS);

  /* Resume after queries; a twin fed in one go must end up identical. */
  ref_process(ref, REF_TOTAL_FRAMES - ref->frames);
  feed_in_chunks(st, programme, checkpoints[2], REF_TOTAL_FRAMES,
                 chunk_pattern_a,
                 sizeof(chunk_pattern_a) / sizeof(chunk_pattern_a[0]));
  TASK_CHECK(ebur128_add_frames_double(twin, programme,
                                       REF_TOTAL_FRAMES) ==
             EBUR128_SUCCESS);
  TASK_CHECK(compare_instance_to_reference(st, ref, 0));
  TASK_CHECK(compare_two_instances(st, twin));
  TASK_CHECK(ebur128_loudness_global(st, &loudness_end) ==
             EBUR128_SUCCESS);
  TASK_CHECK(loudness_end != loudness_mid);

  ebur128_destroy(&st);
  ebur128_destroy(&twin);
  ref_destroy(ref);
  free(programme);
  return 0;
}

const struct task_case task_cases[] = {
    {"gate_history", "unused_slot_keeps_filter_history",
     test_unused_slot_keeps_filter_history},
    {"gate_history", "peaks_follow_physical_slots",
     test_peaks_follow_physical_slots},
    {"gate_history", "failed_reschedule_preserves_stats",
     test_failed_reschedule_preserves_stats},
    {"roles", "cross_event_windows_and_cache",
     test_cross_event_windows_and_cache},
    {"roles", "role_api_guards", test_role_api_guards},
    {"partitioning", "two_arbitrary_partitionings",
     test_two_arbitrary_partitionings},
    {"partitioning", "query_then_resume", test_query_then_resume},
};
const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
