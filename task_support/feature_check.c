/*
 * Feature checks for the optional per-frame channel role schedule mode.
 *
 * Every production result is cross-checked against an independent reference
 * that:
 *   - generates the same multi-slot interleaved PCM,
 *   - runs the known BS.1770 K-weighting filter recursion itself, per
 *     physical slot (UNUSED slots are filtered too),
 *   - weights every filtered sample with the role of its slot at that exact
 *     absolute sample frame,
 *   - re-implements the 400 ms / 3 s gating blocks, both BS.1770 gates and
 *     the EBU 3342 LRA collection rhythm.
 */
#include <ebur128.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"

#define CH 3u
#define SR 48000ul
#define F100 ((unsigned long) ((SR + 5) / 10)) /* 4800 frames */
#define M_FRAMES (4ul * F100)                  /* momentary: 400 ms */
#define S_FRAMES (30ul * F100)                 /* short term: 3 s   */
#define N_TOTAL ((size_t) 200000)              /* ~4.17 s           */
#define E1 ((unsigned long long) 7237)         /* unaligned to 100 ms */
#define E2 ((unsigned long long) 14501)        /* unaligned to 100 ms */

static const double PI = 3.14159265358979323846;

/* --------------------------- test signal --------------------------- */

static float slot_sample(unsigned int c, size_t n) {
  double t = (double) n / (double) SR;
  switch (c) {
    case 0: return (float) (0.10 * sin(2.0 * PI * 220.0 * t));
    case 1:
      return (float) (0.20 * sin(2.0 * PI * 440.0 * t) *
                      (1.0 + 0.30 * sin(2.0 * PI * 0.5 * t)));
    default:
      return (float) (0.15 * sin(2.0 * PI * 660.0 * t + 0.7) *
                      (1.0 + 0.25 * sin(2.0 * PI * 0.37 * t)));
  }
}

static float* make_pcm(void) {
  float* pcm = (float*) malloc(N_TOTAL * CH * sizeof(float));
  size_t n;
  if (!pcm) return NULL;
  for (n = 0; n < N_TOTAL; ++n) {
    unsigned int c;
    for (c = 0; c < CH; ++c) {
      pcm[n * CH + c] = slot_sample(c, n);
    }
  }
  return pcm;
}

/* ---------------------- independent K weighting -------------------- */

struct ref_filter {
  double b[5];
  double a[5];
};

static void ref_init_filter(struct ref_filter* f) {
  double f0 = 1681.974450955533;
  double G = 3.999843853973347;
  double Q = 0.7071752369554196;
  double K = tan(PI * f0 / (double) SR);
  double Vh = pow(10.0, G / 20.0);
  double Vb = pow(Vh, 0.4996667741545416);
  double pb[3] = {0.0, 0.0, 0.0};
  double pa[3] = {1.0, 0.0, 0.0};
  double rb[3] = {1.0, -2.0, 1.0};
  double ra[3] = {1.0, 0.0, 0.0};
  double a0 = 1.0 + K / Q + K * K;
  pb[0] = (Vh + Vb * K / Q + K * K) / a0;
  pb[1] = 2.0 * (K * K - Vh) / a0;
  pb[2] = (Vh - Vb * K / Q + K * K) / a0;
  pa[1] = 2.0 * (K * K - 1.0) / a0;
  pa[2] = (1.0 - K / Q + K * K) / a0;

  f0 = 38.13547087602444;
  Q = 0.5003270373238773;
  K = tan(PI * f0 / (double) SR);
  ra[1] = 2.0 * (K * K - 1.0) / (1.0 + K / Q + K * K);
  ra[2] = (1.0 - K / Q + K * K) / (1.0 + K / Q + K * K);

  f->b[0] = pb[0] * rb[0];
  f->b[1] = pb[0] * rb[1] + pb[1] * rb[0];
  f->b[2] = pb[0] * rb[2] + pb[1] * rb[1] + pb[2] * rb[0];
  f->b[3] = pb[1] * rb[2] + pb[2] * rb[1];
  f->b[4] = pb[2] * rb[2];
  f->a[0] = pa[0] * ra[0];
  f->a[1] = pa[0] * ra[1] + pa[1] * ra[0];
  f->a[2] = pa[0] * ra[2] + pa[1] * ra[1] + pa[2] * ra[0];
  f->a[3] = pa[1] * ra[2] + pa[2] * ra[1];
  f->a[4] = pa[2] * ra[2];
}

/* All slots are filtered from programme start, even the UNUSED one. */
static double* ref_filter_all(const float* pcm) {
  struct ref_filter f;
  double v[CH][5];
  double* out;
  size_t n;
  unsigned int c;

  ref_init_filter(&f);
  memset(v, 0, sizeof(v));
  out = (double*) malloc(N_TOTAL * CH * sizeof(double));
  if (!out) return NULL;

  for (n = 0; n < N_TOTAL; ++n) {
    for (c = 0; c < CH; ++c) {
      double input = (double) pcm[n * CH + c];
      v[c][0] = input - f.a[1] * v[c][1] - f.a[2] * v[c][2] -
                f.a[3] * v[c][3] - f.a[4] * v[c][4];
      out[n * CH + c] = f.b[0] * v[c][0] + f.b[1] * v[c][1] +
                        f.b[2] * v[c][2] + f.b[3] * v[c][3] +
                        f.b[4] * v[c][4];
      v[c][4] = v[c][3];
      v[c][3] = v[c][2];
      v[c][2] = v[c][1];
      v[c][1] = v[c][0];
    }
  }
  return out;
}

/* ----------------------------- role tables ------------------------- */

struct ref_event {
  unsigned long long frame;
  int table[CH];
};

struct ref_schedule {
  const struct ref_event* events;
  size_t count;
};

static const int table0[CH] = {EBUR128_UNUSED, EBUR128_CENTER,
                               EBUR128_LEFT_SURROUND};
static const int table1[CH] = {EBUR128_CENTER, EBUR128_CENTER,
                               EBUR128_LEFT_SURROUND};
static const int table2[CH] = {EBUR128_CENTER, EBUR128_LEFT_SURROUND,
                               EBUR128_CENTER};

static const struct ref_event default_events[] = {
    {0, {EBUR128_UNUSED, EBUR128_CENTER, EBUR128_LEFT_SURROUND}},
    {E1, {EBUR128_CENTER, EBUR128_CENTER, EBUR128_LEFT_SURROUND}},
    {E2, {EBUR128_CENTER, EBUR128_LEFT_SURROUND, EBUR128_CENTER}}};
static const struct ref_schedule default_schedule = {default_events, 3};

static const struct ref_event centered_events[] = {
    {0, {EBUR128_CENTER, EBUR128_CENTER, EBUR128_LEFT_SURROUND}},
    {E1, {EBUR128_CENTER, EBUR128_CENTER, EBUR128_LEFT_SURROUND}},
    {E2, {EBUR128_CENTER, EBUR128_LEFT_SURROUND, EBUR128_CENTER}}};
static const struct ref_schedule centered_schedule = {centered_events, 3};

static int ref_role(const struct ref_schedule* sched,
                    unsigned long long frame,
                    unsigned int c) {
  size_t i = 0;
  while (i + 1 < sched->count && sched->events[i + 1].frame <= frame) {
    ++i;
  }
  return sched->events[i].table[c];
}

static double ref_weight(int role) {
  if (role == EBUR128_UNUSED) return 0.0;
  if (role == EBUR128_Mp110 || role == EBUR128_Mm110 ||
      role == EBUR128_Mp060 || role == EBUR128_Mm060 ||
      role == EBUR128_Mp090 || role == EBUR128_Mm090) {
    return 1.41;
  }
  if (role == EBUR128_DUAL_MONO) return 2.0;
  return 1.0;
}

static double ref_frame_energy(const struct ref_schedule* sched,
                               const double* filt,
                               size_t n) {
  double e = 0.0;
  unsigned int c;
  for (c = 0; c < CH; ++c) {
    double y = filt[n * CH + c];
    e += ref_weight(ref_role(sched, (unsigned long long) n, c)) * y * y;
  }
  return e;
}

/* Mean weighted energy over [end-len, end); frames below 0 count as zero,
 * exactly like the library's ring of stale zeros before start-up. */
static double ref_window_energy(const struct ref_schedule* sched,
                                const double* filt,
                                size_t end,
                                size_t len) {
  double sum = 0.0;
  size_t first = len > end ? 0 : end - len;
  size_t n;
  for (n = first; n < end; ++n) {
    sum += ref_frame_energy(sched, filt, n);
  }
  return sum / (double) len;
}

static double ref_loudness(double energy) {
  return 10.0 * log10(energy) - 0.691;
}

static double gate_b0;

static void init_ref_constants(void) {
  if (gate_b0 == 0.0) {
    gate_b0 = pow(10.0, (-70.0 + 0.691) / 10.0);
  }
}

/* 400 ms gating block energies, ends at 400ms, 500ms, ... */
static double* ref_gating_blocks(const struct ref_schedule* sched,
                                 const double* filt,
                                 size_t at_frame,
                                 size_t* count_out) {
  size_t cap = at_frame / F100 + 1;
  double* blocks = (double*) malloc(cap * sizeof(double));
  size_t count = 0;
  size_t end;
  if (!blocks) return NULL;
  for (end = M_FRAMES; end <= at_frame; end += F100) {
    double e = ref_window_energy(sched, filt, end, M_FRAMES);
    if (e >= gate_b0) blocks[count++] = e;
  }
  *count_out = count;
  return blocks;
}

static int ref_global(const struct ref_schedule* sched,
                      const double* filt,
                      size_t at_frame,
                      double* out_loudness,
                      double* out_rel_threshold) {
  size_t count = 0;
  double* blocks = ref_gating_blocks(sched, filt, at_frame, &count);
  double mean, rel, gated_sum;
  size_t i, gated_count;
  if (!blocks) return -1;
  if (!count) {
    *out_loudness = -HUGE_VAL;
    *out_rel_threshold = -70.0;
    free(blocks);
    return 0;
  }
  mean = 0.0;
  for (i = 0; i < count; ++i) mean += blocks[i];
  mean /= (double) count;
  rel = mean * pow(10.0, -10.0 / 10.0);
  gated_sum = 0.0;
  gated_count = 0;
  for (i = 0; i < count; ++i) {
    if (blocks[i] >= rel) {
      gated_sum += blocks[i];
      ++gated_count;
    }
  }
  *out_rel_threshold = ref_loudness(rel);
  if (!gated_count) {
    *out_loudness = -HUGE_VAL;
  } else {
    *out_loudness = ref_loudness(gated_sum / (double) gated_count);
  }
  free(blocks);
  return 0;
}

static int double_cmp(const void* p1, const void* p2) {
  double a = *(const double*) p1;
  double b = *(const double*) p2;
  return (a > b) - (a < b);
}

/* EBU 3342 short-term blocks: first ends at 3 s, then every 1 s. */
static double ref_lra(const struct ref_schedule* sched,
                      const double* filt,
                      size_t at_frame) {
  size_t cap = at_frame / (10 * F100) + 2;
  double* stl = (double*) malloc(cap * sizeof(double));
  size_t n = 0;
  size_t end;
  double power, integrated, h_en, l_en;
  double* relgated;
  size_t relgated_size;
  if (!stl) return 0.0;
  for (end = S_FRAMES; end <= at_frame; end += 10 * F100) {
    double e = ref_window_energy(sched, filt, end, S_FRAMES);
    if (e >= gate_b0) stl[n++] = e;
  }
  if (!n) {
    free(stl);
    return 0.0;
  }
  power = 0.0;
  for (end = 0; end < n; ++end) power += stl[end];
  power /= (double) n;
  integrated = pow(10.0, -20.0 / 10.0) * power;
  qsort(stl, n, sizeof(double), double_cmp);
  relgated = stl;
  relgated_size = n;
  while (relgated_size > 0 && *relgated < integrated) {
    ++relgated;
    --relgated_size;
  }
  if (!relgated_size) {
    free(stl);
    return 0.0;
  }
  h_en = relgated[(size_t) ((double) (relgated_size - 1) * 0.95 + 0.5)];
  l_en = relgated[(size_t) ((double) (relgated_size - 1) * 0.10 + 0.5)];
  free(stl);
  return ref_loudness(h_en) - ref_loudness(l_en);
}

/* --------------------------- comparison ---------------------------- */

static int loudness_equal(double got, double ref) {
  if (isinf(got) || isinf(ref)) {
    return isinf(got) && isinf(ref) && (signbit(got) == signbit(ref));
  }
  return fabs(got - ref) <= 1e-7;
}

static int check_momentary(ebur128_state* st,
                           const struct ref_schedule* sched,
                           const double* filt,
                           size_t at_frame) {
  double got, ref;
  TASK_CHECK(ebur128_loudness_momentary(st, &got) == EBUR128_SUCCESS);
  ref = ref_loudness(ref_window_energy(sched, filt, at_frame, M_FRAMES));
  TASK_CHECK(loudness_equal(got, ref));
  return 0;
}

static int check_shortterm(ebur128_state* st,
                           const struct ref_schedule* sched,
                           const double* filt,
                           size_t at_frame) {
  double got, ref;
  TASK_CHECK(ebur128_loudness_shortterm(st, &got) == EBUR128_SUCCESS);
  ref = ref_loudness(ref_window_energy(sched, filt, at_frame, S_FRAMES));
  TASK_CHECK(loudness_equal(got, ref));
  return 0;
}

static int check_window_ms(ebur128_state* st,
                           const struct ref_schedule* sched,
                           const double* filt,
                           size_t at_frame,
                           unsigned long window_ms) {
  size_t len = (size_t) ((unsigned long long) SR * window_ms / 1000u);
  double got, ref;
  TASK_CHECK(ebur128_loudness_window(st, window_ms, &got) ==
             EBUR128_SUCCESS);
  ref = ref_loudness(ref_window_energy(sched, filt, at_frame, len));
  TASK_CHECK(loudness_equal(got, ref));
  return 0;
}

static int check_global_tol(ebur128_state* st,
                            const struct ref_schedule* sched,
                            const double* filt,
                            size_t at_frame,
                            double tol) {
  double got, ref_loud, got_rel, ref_rel;
  TASK_CHECK(ebur128_loudness_global(st, &got) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_relative_threshold(st, &got_rel) == EBUR128_SUCCESS);
  TASK_CHECK(ref_global(sched, filt, at_frame, &ref_loud, &ref_rel) == 0);
  TASK_CHECK(fabs(got - ref_loud) <= tol);
  TASK_CHECK(fabs(got_rel - ref_rel) <= tol);
  return 0;
}

static int check_global(ebur128_state* st,
                        const struct ref_schedule* sched,
                        const double* filt,
                        size_t at_frame) {
  return check_global_tol(st, sched, filt, at_frame, 1e-7);
}

static int check_lra_tol(ebur128_state* st,
                         const struct ref_schedule* sched,
                         const double* filt,
                         size_t at_frame,
                         double tol) {
  double got, ref;
  TASK_CHECK(ebur128_loudness_range(st, &got) == EBUR128_SUCCESS);
  ref = ref_lra(sched, filt, at_frame);
  TASK_CHECK(fabs(got - ref) <= tol);
  return 0;
}

static int check_lra(ebur128_state* st,
                     const struct ref_schedule* sched,
                     const double* filt,
                     size_t at_frame) {
  return check_lra_tol(st, sched, filt, at_frame, 1e-7);
}

/* ----------------------------- feeding ----------------------------- */

struct feeder {
  const float* pcm;
  size_t cursor;
  unsigned int step;
};

static const size_t pattern_a[] = {4097, 8191, 13, 777};
static const size_t pattern_b[] = {1, 5000, 333, 12000, 7};

static void feeder_init(struct feeder* fd, const float* pcm, int pattern) {
  fd->pcm = pcm;
  fd->cursor = 0;
  fd->step = (unsigned int) (pattern == 0 ? 0 : 100);
}

static int feed_to(ebur128_state* st, struct feeder* fd, size_t target) {
  const size_t* pat = fd->step < 100 ? pattern_a : pattern_b;
  size_t plen = fd->step < 100 ? sizeof(pattern_a) / sizeof(pattern_a[0])
                               : sizeof(pattern_b) / sizeof(pattern_b[0]);
  while (fd->cursor < target) {
    size_t chunk = pat[fd->step % plen];
    int rc;
    if (chunk > target - fd->cursor) chunk = target - fd->cursor;
    rc = ebur128_add_frames_float(st, fd->pcm + fd->cursor * CH, chunk);
    TASK_CHECK(rc == EBUR128_SUCCESS);
    fd->cursor += chunk;
    ++fd->step;
  }
  return 0;
}

static void submit_schedule(ebur128_state* st,
                            const struct ref_schedule* sched) {
  size_t i;
  (void) ebur128_enable_channel_schedule(st);
  for (i = 0; i < sched->count; ++i) {
    (void) ebur128_set_channel_schedule(st, sched->events[i].frame,
                                        sched->events[i].table, CH);
  }
}

static ebur128_state* make_scheduled(const struct ref_schedule* sched) {
  ebur128_state* st = ebur128_init(
      CH, SR, EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
  if (!st) return NULL;
  submit_schedule(st, sched);
  return st;
}

static const size_t query_frames[] = {19200, 20000, 26437, 50000, 100000,
                                      144000, 144001, 159999, N_TOTAL};

static int run_full_checks(ebur128_state* st,
                           struct feeder* fd,
                           const struct ref_schedule* sched,
                           const double* filt,
                           int mid_queries) {
  size_t qi;
  for (qi = 0; qi < sizeof(query_frames) / sizeof(query_frames[0]); ++qi) {
    size_t at = query_frames[qi];
    TASK_CHECK(feed_to(st, fd, at) == 0);
    TASK_CHECK(check_momentary(st, sched, filt, at) == 0);
    if (at >= S_FRAMES) {
      TASK_CHECK(check_shortterm(st, sched, filt, at) == 0);
    }
    TASK_CHECK(check_window_ms(st, sched, filt, at, 777) == 0);
    if (at >= 72000) {
      TASK_CHECK(check_window_ms(st, sched, filt, at, 1500) == 0);
    }
    if (mid_queries && (at == 50000 || at == 144001)) {
      TASK_CHECK(check_global(st, sched, filt, at) == 0);
      TASK_CHECK(check_lra(st, sched, filt, at) == 0);
    }
  }
  TASK_CHECK(check_global(st, sched, filt, N_TOTAL) == 0);
  TASK_CHECK(check_lra(st, sched, filt, N_TOTAL) == 0);
  {
    double ignored;
    TASK_CHECK(ebur128_loudness_window(st, 3001, &ignored) ==
               EBUR128_ERROR_INVALID_MODE);
  }
  return 0;
}

/* ============================ gate_history ========================= */

/* UNUSED slot keeps its K-filter history warm, and both gates plus LRA
 * reproduce the per-frame reference across all query points. */
static int case_history_and_gates(void) {
  float* pcm = make_pcm();
  double* filt;
  ebur128_state* st;
  struct feeder fd;
  init_ref_constants();
  TASK_CHECK(pcm != NULL);
  filt = ref_filter_all(pcm);
  TASK_CHECK(filt != NULL);
  st = make_scheduled(&default_schedule);
  TASK_CHECK(st != NULL);
  feeder_init(&fd, pcm, 0);
  TASK_CHECK(run_full_checks(st, &fd, &default_schedule, filt, 1) == 0);
  ebur128_destroy(&st);
  TASK_CHECK(st == NULL);
  free(filt);
  free(pcm);
  return 0;
}

/* A slot that is UNUSED until E1 must have identical filter state at E1 to a
 * slot weighted all along: after the momentary/short-term windows only
 * contain post-E1 frames both instances must agree exactly. */
static int case_unused_keeps_filtering(void) {
  float* pcm = make_pcm();
  double* filt;
  ebur128_state *a, *b;
  struct feeder fa, fb;
  double ma, mb, sa, sb;
  init_ref_constants();
  TASK_CHECK(pcm != NULL);
  filt = ref_filter_all(pcm);
  TASK_CHECK(filt != NULL);
  a = make_scheduled(&default_schedule);
  b = make_scheduled(&centered_schedule);
  TASK_CHECK(a != NULL && b != NULL);
  feeder_init(&fa, pcm, 0);
  feeder_init(&fb, pcm, 1);
  TASK_CHECK(feed_to(a, &fa, N_TOTAL) == 0);
  TASK_CHECK(feed_to(b, &fb, N_TOTAL) == 0);
  /* momentary window at N_TOTAL starts at 180800, long after E1/E2 */
  TASK_CHECK(ebur128_loudness_momentary(a, &ma) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_momentary(b, &mb) == EBUR128_SUCCESS);
  TASK_CHECK(fabs(ma - mb) <= 1e-12);
  TASK_CHECK(check_momentary(a, &default_schedule, filt, N_TOTAL) == 0);
  TASK_CHECK(check_momentary(b, &centered_schedule, filt, N_TOTAL) == 0);
  TASK_CHECK(ebur128_loudness_shortterm(a, &sa) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_shortterm(b, &sb) == EBUR128_SUCCESS);
  TASK_CHECK(fabs(sa - sb) <= 1e-12);
  ebur128_destroy(&a);
  ebur128_destroy(&b);
  free(filt);
  free(pcm);
  return 0;
}

/* =============================== roles ============================= */

/* Unaligned role events: one window spanning all three tables, ring
 * wraparound and no whole cached block attributed to one role. */
static int case_three_tables_and_wrap(void) {
  float* pcm = make_pcm();
  double* filt;
  ebur128_state* st;
  struct feeder fd;
  init_ref_constants();
  TASK_CHECK(pcm != NULL);
  filt = ref_filter_all(pcm);
  TASK_CHECK(filt != NULL);
  st = make_scheduled(&default_schedule);
  TASK_CHECK(st != NULL);
  feeder_init(&fd, pcm, 0);
  /* momentary window [800, 20000) contains both events -> three tables */
  TASK_CHECK(E1 > 800 && E2 < 20000);
  TASK_CHECK(feed_to(st, &fd, 20000) == 0);
  TASK_CHECK(check_momentary(st, &default_schedule, filt, 20000) == 0);
  TASK_CHECK(check_window_ms(st, &default_schedule, filt, 20000, 400) == 0);
  /* ring (144000 frames) is just about to wrap, event frame unaligned */
  TASK_CHECK(feed_to(st, &fd, 144001) == 0);
  TASK_CHECK(check_momentary(st, &default_schedule, filt, 144001) == 0);
  TASK_CHECK(check_shortterm(st, &default_schedule, filt, 144001) == 0);
  /* after wraparound */
  TASK_CHECK(feed_to(st, &fd, N_TOTAL) == 0);
  TASK_CHECK(check_momentary(st, &default_schedule, filt, N_TOTAL) == 0);
  TASK_CHECK(check_shortterm(st, &default_schedule, filt, N_TOTAL) == 0);
  TASK_CHECK(check_window_ms(st, &default_schedule, filt, N_TOTAL, 777) == 0);
  ebur128_destroy(&st);
  free(filt);
  free(pcm);
  return 0;
}

/* Rejected submissions keep the previous schedule; last valid same-frame
 * submission wins; caller array mutation is isolated; zero-frame input does
 * not advance time. */
static int case_rejections_and_replacements(void) {
  float* pcm = make_pcm();
  double* filt;
  ebur128_state *st, *ref_st;
  struct feeder fd, fd_ref;
  int bad[CH] = {EBUR128_CENTER, 999, EBUR128_LEFT_SURROUND};
  int dual[CH] = {EBUR128_DUAL_MONO, EBUR128_CENTER, EBUR128_CENTER};
  int scratch[CH];
  double g1, g2, m1, m2;
  /* default tables plus two later, valid events */
  struct ref_event extra_events[5];
  struct ref_schedule extra_schedule;
  init_ref_constants();
  TASK_CHECK(pcm != NULL);
  filt = ref_filter_all(pcm);
  TASK_CHECK(filt != NULL);

  st = make_scheduled(&default_schedule);
  ref_st = make_scheduled(&default_schedule);
  TASK_CHECK(st != NULL && ref_st != NULL);

  /* invalid role / DUAL_MONO with several channels / NULL table */
  TASK_CHECK(ebur128_set_channel_schedule(st, 30000, bad, CH) ==
             EBUR128_ERROR_INVALID_CHANNEL_INDEX);
  TASK_CHECK(ebur128_set_channel_schedule(st, 30000, dual, CH) ==
             EBUR128_ERROR_INVALID_CHANNEL_INDEX);
  TASK_CHECK(ebur128_set_channel_schedule(st, 30000, NULL, CH) ==
             EBUR128_ERROR_INVALID_CHANNEL_INDEX);
  /* wrong channel count leaves the previous schedule untouched */
  TASK_CHECK(ebur128_set_channel_schedule(st, 30000, bad, CH - 1) ==
             EBUR128_ERROR_INVALID_CHANNEL_INDEX);
  TASK_CHECK(ebur128_set_channel_schedule(st, 30000, bad, CH + 1) ==
             EBUR128_ERROR_INVALID_CHANNEL_INDEX);

  feeder_init(&fd, pcm, 0);
  feeder_init(&fd_ref, pcm, 1);
  TASK_CHECK(feed_to(st, &fd, 40000) == 0);
  TASK_CHECK(feed_to(ref_st, &fd_ref, 40000) == 0);

  /* past frames are rejected and leave statistics untouched */
  TASK_CHECK(ebur128_set_channel_schedule(st, 39999, bad, CH) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(ebur128_set_channel_schedule(st, 0, scratch, CH) ==
             EBUR128_ERROR_INVALID_MODE);

  /* zero-frame input must not advance the clock */
  TASK_CHECK(ebur128_add_frames_float(st, pcm, 0) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(st, NULL, 0) == EBUR128_SUCCESS);
  /* frame 40000 (current position) is still schedulable */
  TASK_CHECK(ebur128_set_channel_schedule(st, 40000, table2, CH) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_set_channel_schedule(ref_st, 40000, table2, CH) ==
             EBUR128_SUCCESS);

  /* same-frame replacement: last valid submission wins */
  memcpy(scratch, table1, sizeof(scratch));
  TASK_CHECK(ebur128_set_channel_schedule(st, 60000, scratch, CH) ==
             EBUR128_SUCCESS);
  scratch[0] = EBUR128_UNUSED; /* mutating caller memory must not matter */
  TASK_CHECK(ebur128_set_channel_schedule(st, 60000, table1, CH) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_set_channel_schedule(ref_st, 60000, table1, CH) ==
             EBUR128_SUCCESS);

  /* independent reference with the same event list */
  memcpy(extra_events, default_events, sizeof(default_events));
  extra_events[3].frame = 40000;
  memcpy(extra_events[3].table, table2, sizeof(table2));
  extra_events[4].frame = 60000;
  memcpy(extra_events[4].table, table1, sizeof(table1));
  extra_schedule.events = extra_events;
  extra_schedule.count = 5;

  TASK_CHECK(feed_to(st, &fd, N_TOTAL) == 0);
  TASK_CHECK(feed_to(ref_st, &fd_ref, N_TOTAL) == 0);
  TASK_CHECK(ebur128_loudness_global(st, &g1) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(ref_st, &g2) == EBUR128_SUCCESS);
  TASK_CHECK(fabs(g1 - g2) <= 1e-12);
  TASK_CHECK(check_global(st, &extra_schedule, filt, N_TOTAL) == 0);
  TASK_CHECK(ebur128_loudness_momentary(st, &m1) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_momentary(ref_st, &m2) == EBUR128_SUCCESS);
  TASK_CHECK(fabs(m1 - m2) <= 1e-12);
  TASK_CHECK(check_momentary(st, &extra_schedule, filt, N_TOTAL) == 0);
  TASK_CHECK(check_lra(st, &extra_schedule, filt, N_TOTAL) == 0);

  ebur128_destroy(&st);
  ebur128_destroy(&ref_st);
  free(filt);
  free(pcm);
  return 0;
}

static int case_api_guards(void) {
  ebur128_state* st = ebur128_init(
      CH, SR, EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
  ebur128_state* late = ebur128_init(
      CH, SR, EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
  int table[CH] = {EBUR128_CENTER, EBUR128_CENTER, EBUR128_CENTER};
  float frame[CH] = {0.1f, 0.1f, 0.1f};
  TASK_CHECK(st != NULL && late != NULL);
  init_ref_constants();
  /* schedule API before enabling */
  TASK_CHECK(ebur128_set_channel_schedule(st, 0, table, CH) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(ebur128_enable_channel_schedule(st) == EBUR128_SUCCESS);
  /* enabling twice is harmless and idempotent */
  TASK_CHECK(ebur128_enable_channel_schedule(st) == EBUR128_SUCCESS);
  /* old set_channel is now forbidden */
  TASK_CHECK(ebur128_set_channel(st, 0, EBUR128_RIGHT) ==
             EBUR128_ERROR_INVALID_MODE);
  TASK_CHECK(ebur128_add_frames_float(st, frame, 1) == EBUR128_SUCCESS);
  /* past frame rejected */
  TASK_CHECK(ebur128_set_channel_schedule(st, 0, table, CH) ==
             EBUR128_ERROR_INVALID_MODE);
  /* frame at the current position is still accepted */
  TASK_CHECK(ebur128_set_channel_schedule(st, 1, table, CH) ==
             EBUR128_SUCCESS);

  /* on a plain instance, enabling after the first non-empty input fails,
   * and zero-frame input does not make the instance "started" */
  TASK_CHECK(ebur128_add_frames_float(late, frame, 0) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_enable_channel_schedule(late) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(late, frame, 1) == EBUR128_SUCCESS);
  {
    ebur128_state* late2 = ebur128_init(
        CH, SR,
        EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
    TASK_CHECK(late2 != NULL);
    TASK_CHECK(ebur128_add_frames_float(late2, frame, 1) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_enable_channel_schedule(late2) ==
               EBUR128_ERROR_INVALID_MODE);
    ebur128_destroy(&late2);
  }
  ebur128_destroy(&late);
  ebur128_destroy(&st);
  return 0;
}

/* Sample peak and true peak follow physical slots, not their current role. */
static int case_peaks_follow_physical_slots(void) {
  float* pcm = make_pcm();
  ebur128_state *plain, *sched;
  int unused_only[CH] = {EBUR128_UNUSED, EBUR128_UNUSED, EBUR128_UNUSED};
  unsigned int c;
  TASK_CHECK(pcm != NULL);
  plain = ebur128_init(
      CH, SR, EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
  sched = ebur128_init(
      CH, SR, EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(plain != NULL && sched != NULL);
  TASK_CHECK(ebur128_enable_channel_schedule(sched) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_set_channel_schedule(sched, 0, unused_only, CH) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(plain, pcm, N_TOTAL) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_float(sched, pcm, N_TOTAL) ==
             EBUR128_SUCCESS);
  for (c = 0; c < CH; ++c) {
    double p_sp, p_tp, p_psp, p_ptp;
    double s_sp, s_tp, s_psp, s_ptp;
    TASK_CHECK(ebur128_sample_peak(plain, c, &p_sp) == EBUR128_SUCCESS);
    TASK_CHECK(ebur128_true_peak(plain, c, &p_tp) == EBUR128_SUCCESS);
    TASK_CHECK(ebur128_prev_sample_peak(plain, c, &p_psp) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_prev_true_peak(plain, c, &p_ptp) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_sample_peak(sched, c, &s_sp) == EBUR128_SUCCESS);
    TASK_CHECK(ebur128_true_peak(sched, c, &s_tp) == EBUR128_SUCCESS);
    TASK_CHECK(ebur128_prev_sample_peak(sched, c, &s_psp) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_prev_true_peak(sched, c, &s_ptp) ==
               EBUR128_SUCCESS);
    TASK_CHECK(s_sp == p_sp && s_sp > 0.0);
    TASK_CHECK(s_tp == p_tp && s_tp > 0.0);
    TASK_CHECK(s_psp == p_psp);
    TASK_CHECK(s_ptp == p_ptp);
  }
  ebur128_destroy(&plain);
  ebur128_destroy(&sched);
  free(pcm);
  return 0;
}

/* ========================== partitioning =========================== */

/* Two arbitrary chunkings, mid-stream queries and a constant schedule must
 * all converge on the same numbers, matching the reference. */
static int case_chunk_partitions(void) {
  static const int def_map[CH] = {EBUR128_LEFT, EBUR128_RIGHT,
                                  EBUR128_CENTER};
  static const struct ref_event const_events[] = {
      {0, {EBUR128_LEFT, EBUR128_RIGHT, EBUR128_CENTER}}};
  static const struct ref_schedule const_schedule = {const_events, 1};
  float* pcm = make_pcm();
  double* filt;
  ebur128_state *a, *b, *constant;
  struct feeder fa, fb, fc;
  double a_g, b_g, c_g, a_lra, b_lra;
  TASK_CHECK(pcm != NULL);
  filt = ref_filter_all(pcm);
  TASK_CHECK(filt != NULL);
  init_ref_constants();

  a = make_scheduled(&default_schedule);
  b = make_scheduled(&default_schedule);
  constant = ebur128_init(
      CH, SR, EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(a != NULL && b != NULL && constant != NULL);
  TASK_CHECK(ebur128_enable_channel_schedule(constant) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_set_channel_schedule(constant, 0, def_map, CH) ==
             EBUR128_SUCCESS);

  feeder_init(&fa, pcm, 0);
  feeder_init(&fb, pcm, 1);
  feeder_init(&fc, pcm, 0);
  TASK_CHECK(run_full_checks(a, &fa, &default_schedule, filt, 1) == 0);
  TASK_CHECK(feed_to(b, &fb, N_TOTAL) == 0);
  TASK_CHECK(feed_to(constant, &fc, N_TOTAL) == 0);

  TASK_CHECK(ebur128_loudness_global(a, &a_g) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(b, &b_g) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(constant, &c_g) == EBUR128_SUCCESS);
  TASK_CHECK(fabs(a_g - b_g) <= 1e-12);
  TASK_CHECK(check_global(b, &default_schedule, filt, N_TOTAL) == 0);

  TASK_CHECK(ebur128_loudness_range(a, &a_lra) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_range(b, &b_lra) == EBUR128_SUCCESS);
  TASK_CHECK(fabs(a_lra - b_lra) <= 1e-12);

  /* constant schedule must equal a plain instance with the same map */
  {
    ebur128_state* plain = ebur128_init(
        CH, SR,
        EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
    double p_g;
    TASK_CHECK(plain != NULL);
    TASK_CHECK(ebur128_add_frames_float(plain, pcm, N_TOTAL) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_loudness_global(plain, &p_g) == EBUR128_SUCCESS);
    TASK_CHECK(fabs(p_g - c_g) <= 1e-12);
    TASK_CHECK(check_global(constant, &const_schedule, filt, N_TOTAL) == 0);
    ebur128_destroy(&plain);
  }

  ebur128_destroy(&a);
  ebur128_destroy(&b);
  ebur128_destroy(&constant);
  free(filt);
  free(pcm);
  return 0;
}

/* Histogram mode must apply the same per-frame roles through the histogram
 * gating path. */
static int case_histogram_mode(void) {
  float* pcm = make_pcm();
  double* filt;
  ebur128_state* st;
  struct feeder fd;
  init_ref_constants();
  TASK_CHECK(pcm != NULL);
  filt = ref_filter_all(pcm);
  TASK_CHECK(filt != NULL);
  st = ebur128_init(CH, SR,
                    EBUR128_MODE_I | EBUR128_MODE_LRA |
                        EBUR128_MODE_HISTOGRAM | EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  submit_schedule(st, &default_schedule);
  feeder_init(&fd, pcm, 0);
  TASK_CHECK(feed_to(st, &fd, N_TOTAL) == 0);
  /* histogram bins are 0.1 LU wide, so results match the continuous
   * reference only within one bin */
  TASK_CHECK(check_global_tol(st, &default_schedule, filt, N_TOTAL, 0.11) ==
             0);
  TASK_CHECK(check_lra_tol(st, &default_schedule, filt, N_TOTAL, 0.11) == 0);
  TASK_CHECK(check_momentary(st, &default_schedule, filt, N_TOTAL) == 0);
  TASK_CHECK(check_shortterm(st, &default_schedule, filt, N_TOTAL) == 0);
  ebur128_destroy(&st);
  free(filt);
  free(pcm);
  return 0;
}

/* Same programme through all four input sample types; double must match the
 * float path exactly and the integer types only differ by quantization. */
static int case_input_types(void) {
  float* pcm = make_pcm();
  short* sh;
  int* in;
  double* dbl;
  ebur128_state *fst, *sst, *ist, *dst;
  size_t k;
  double f_g, s_g, i_g, d_g, f_lra, s_lra, i_lra, d_lra;
  double f_m, s_m, i_m, d_m;
  init_ref_constants();
  TASK_CHECK(pcm != NULL);
  sh = (short*) malloc(N_TOTAL * CH * sizeof(short));
  in = (int*) malloc(N_TOTAL * CH * sizeof(int));
  dbl = (double*) malloc(N_TOTAL * CH * sizeof(double));
  TASK_CHECK(sh != NULL && in != NULL && dbl != NULL);
  for (k = 0; k < N_TOTAL * CH; ++k) {
    sh[k] = (short) lroundf(pcm[k] * 32767.0f);
    in[k] = (int) lroundf(pcm[k] * 2147483647.0f);
    dbl[k] = (double) pcm[k];
  }
  fst = make_scheduled(&default_schedule);
  sst = make_scheduled(&default_schedule);
  ist = make_scheduled(&default_schedule);
  dst = make_scheduled(&default_schedule);
  TASK_CHECK(fst && sst && ist && dst);
  TASK_CHECK(ebur128_add_frames_float(fst, pcm, N_TOTAL) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_short(sst, sh, N_TOTAL) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_int(ist, in, N_TOTAL) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_add_frames_double(dst, dbl, N_TOTAL) ==
             EBUR128_SUCCESS);

  TASK_CHECK(ebur128_loudness_global(fst, &f_g) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(sst, &s_g) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(ist, &i_g) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(dst, &d_g) == EBUR128_SUCCESS);
  TASK_CHECK(fabs(d_g - f_g) <= 1e-12);
  TASK_CHECK(fabs(s_g - f_g) <= 5e-4);
  TASK_CHECK(fabs(i_g - f_g) <= 1e-6);

  TASK_CHECK(ebur128_loudness_range(fst, &f_lra) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_range(sst, &s_lra) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_range(ist, &i_lra) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_range(dst, &d_lra) == EBUR128_SUCCESS);
  TASK_CHECK(fabs(d_lra - f_lra) <= 1e-12);
  TASK_CHECK(fabs(s_lra - f_lra) <= 1e-3);
  TASK_CHECK(fabs(i_lra - f_lra) <= 1e-6);

  TASK_CHECK(ebur128_loudness_momentary(fst, &f_m) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_momentary(sst, &s_m) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_momentary(ist, &i_m) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_momentary(dst, &d_m) == EBUR128_SUCCESS);
  TASK_CHECK(fabs(d_m - f_m) <= 1e-12);
  TASK_CHECK(fabs(s_m - f_m) <= 5e-4);
  TASK_CHECK(fabs(i_m - f_m) <= 1e-6);

  ebur128_destroy(&fst);
  ebur128_destroy(&sst);
  ebur128_destroy(&ist);
  ebur128_destroy(&dst);
  free(dbl);
  free(in);
  free(sh);
  free(pcm);
  return 0;
}

/* A frame-0 table submitted after enabling replaces the copied initial map. */
static int case_frame0_replacement(void) {
  static const struct ref_event replaced_events[] = {
      {0, {EBUR128_CENTER, EBUR128_CENTER, EBUR128_LEFT_SURROUND}},
      {E1, {EBUR128_CENTER, EBUR128_CENTER, EBUR128_LEFT_SURROUND}},
      {E2, {EBUR128_CENTER, EBUR128_LEFT_SURROUND, EBUR128_CENTER}}};
  static const struct ref_schedule replaced_schedule = {replaced_events, 3};
  float* pcm = make_pcm();
  double* filt;
  ebur128_state* st;
  struct feeder fd;
  init_ref_constants();
  TASK_CHECK(pcm != NULL);
  filt = ref_filter_all(pcm);
  TASK_CHECK(filt != NULL);
  st = ebur128_init(
      CH, SR, EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_enable_channel_schedule(st) == EBUR128_SUCCESS);
  /* first the default frame-0 table, then a legal replacement before any
   * audio has been fed */
  TASK_CHECK(ebur128_set_channel_schedule(st, 0, table0, CH) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_set_channel_schedule(st, 0, table1, CH) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_set_channel_schedule(st, E1, table1, CH) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_set_channel_schedule(st, E2, table2, CH) ==
             EBUR128_SUCCESS);
  feeder_init(&fd, pcm, 0);
  TASK_CHECK(feed_to(st, &fd, N_TOTAL) == 0);
  TASK_CHECK(check_global(st, &replaced_schedule, filt, N_TOTAL) == 0);
  TASK_CHECK(check_lra(st, &replaced_schedule, filt, N_TOTAL) == 0);
  TASK_CHECK(check_momentary(st, &replaced_schedule, filt, N_TOTAL) == 0);
  ebur128_destroy(&st);
  free(filt);
  free(pcm);
  return 0;
}

/* Queries in the middle of a stream must not alter later statistics. */
static int case_query_then_resume(void) {
  float* pcm = make_pcm();
  ebur128_state *queried, *unqueried;
  struct feeder fq, fu;
  double q_g, u_g, q_lra, u_lra, q_m, u_m, q_s, u_s;
  static const size_t pause_at = 97000;
  init_ref_constants();
  TASK_CHECK(pcm != NULL);
  queried = make_scheduled(&default_schedule);
  unqueried = make_scheduled(&default_schedule);
  TASK_CHECK(queried != NULL && unqueried != NULL);
  feeder_init(&fq, pcm, 0);
  feeder_init(&fu, pcm, 1);
  TASK_CHECK(feed_to(queried, &fq, pause_at) == 0);
  /* exercise every read path while the stream is half consumed */
  {
    double tmp;
    TASK_CHECK(ebur128_loudness_momentary(queried, &tmp) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_loudness_shortterm(queried, &tmp) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_loudness_window(queried, 400, &tmp) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_loudness_global(queried, &tmp) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_relative_threshold(queried, &tmp) ==
               EBUR128_SUCCESS);
    TASK_CHECK(ebur128_loudness_range(queried, &tmp) ==
               EBUR128_SUCCESS);
  }
  TASK_CHECK(feed_to(queried, &fq, N_TOTAL) == 0);
  TASK_CHECK(feed_to(unqueried, &fu, N_TOTAL) == 0);
  TASK_CHECK(ebur128_loudness_global(queried, &q_g) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_global(unqueried, &u_g) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_range(queried, &q_lra) == EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_range(unqueried, &u_lra) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_momentary(queried, &q_m) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_momentary(unqueried, &u_m) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_shortterm(queried, &q_s) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_shortterm(unqueried, &u_s) ==
             EBUR128_SUCCESS);
  TASK_CHECK(fabs(q_g - u_g) <= 1e-12);
  TASK_CHECK(fabs(q_lra - u_lra) <= 1e-12);
  TASK_CHECK(fabs(q_m - u_m) <= 1e-12);
  TASK_CHECK(fabs(q_s - u_s) <= 1e-12);
  ebur128_destroy(&queried);
  ebur128_destroy(&unqueried);
  free(pcm);
  return 0;
}

/* Queries before the first complete 400 ms block: the interval contains
 * stale ring zeros, which must stay zero regardless of role mapping. */
static int case_early_query(void) {
  float* pcm = make_pcm();
  double* filt;
  ebur128_state* st;
  static const size_t early = 333;
  double got, ref;
  init_ref_constants();
  TASK_CHECK(pcm != NULL);
  filt = ref_filter_all(pcm);
  TASK_CHECK(filt != NULL);
  st = make_scheduled(&default_schedule);
  TASK_CHECK(st != NULL);
  TASK_CHECK(ebur128_add_frames_float(st, pcm, early) ==
             EBUR128_SUCCESS);
  TASK_CHECK(ebur128_loudness_momentary(st, &got) == EBUR128_SUCCESS);
  ref = ref_loudness(ref_window_energy(&default_schedule, filt, early,
                                       M_FRAMES));
  TASK_CHECK(fabs(got - ref) <= 1e-12);
  /* feeding more after the early query keeps the result consistent */
  TASK_CHECK(ebur128_add_frames_float(st, pcm + early * CH,
                                      20000 - early) ==
             EBUR128_SUCCESS);
  TASK_CHECK(check_momentary(st, &default_schedule, filt, 20000) == 0);
  ebur128_destroy(&st);
  free(filt);
  free(pcm);
  return 0;
}

const struct task_case task_cases[] = {
    {"gate_history", "history_and_gates", case_history_and_gates},
    {"gate_history", "unused_keeps_filtering", case_unused_keeps_filtering},
    {"roles", "three_tables_and_wrap", case_three_tables_and_wrap},
    {"roles", "rejections_and_replacements", case_rejections_and_replacements},
    {"roles", "api_guards", case_api_guards},
    {"roles", "peaks_follow_physical_slots", case_peaks_follow_physical_slots},
    {"roles", "histogram_mode", case_histogram_mode},
    {"roles", "frame0_replacement", case_frame0_replacement},
    {"roles", "early_query", case_early_query},
    {"partitioning", "chunk_partitions", case_chunk_partitions},
    {"partitioning", "input_types", case_input_types},
    {"partitioning", "query_then_resume", case_query_then_resume},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
