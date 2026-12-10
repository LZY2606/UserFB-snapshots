/*
 * aggregate_replay: replays the metrics-aggregator workload against the
 * library and cross-checks the aggregate with a histogram built directly
 * from every raw sample.
 *
 *   - each "round" merges W small per-host histograms into the long-lived
 *     aggregate and records a few samples directly into it;
 *   - the same shards are merged again in a different order / grouping;
 *   - a checkpoint of the aggregate is serialized and restored on a standby
 *     that keeps reusing its own aggregate object, which then keeps recording;
 *   - the CPU time of the merge + record phase is reported.
 *
 * Usage: aggregate_replay [rounds] [shards_per_round] [samples_per_shard] [seed]
 */
#include <inttypes.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "circllhist.h"

static uint64_t rng_state;
static double urand(void) {
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 7;
  rng_state ^= rng_state << 17;
  return (double)(rng_state >> 11) * (1.0 / 9007199254740992.0);
}
static double nrand(void) {
  double u = urand(), v = urand();
  return sqrt(-2.0 * log(u + 1e-300)) * cos(6.283185307179586 * v);
}
/* request latency in ns: cache hits, fast path, slow path, and a heavy tail */
static double latency(void) {
  double r = urand();
  if(r < 0.02) return exp(log(3.0e3) + 1.0 * nrand());
  if(r < 0.60) return exp(log(2.0e5) + 0.6 * nrand());
  if(r < 0.95) return exp(log(5.0e6) + 1.2 * nrand());
  return exp(log(3.0e8) + 2.0 * nrand());
}

static double cpu_now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
  return ts.tv_sec + 1e-9 * ts.tv_nsec;
}

static int R = 40, W = 500, S = 30, D = 200;
static uint64_t SEED = 20261209;

typedef struct {
  histogram_t **shards;   /* R*W shard histograms */
  double *direct;         /* R*D directly recorded samples */
  double *exact;          /* every sample, for exact quantiles */
  long nexact;
} workload_t;

static workload_t wl;

static void build_workload(void) {
  rng_state = SEED;
  wl.shards = calloc((size_t)R * W, sizeof(*wl.shards));
  wl.direct = calloc((size_t)R * D, sizeof(double));
  wl.exact = calloc((size_t)R * (W * S + D), sizeof(double));
  wl.nexact = 0;
  for(int r = 0; r < R; r++) {
    for(int w = 0; w < W; w++) {
      histogram_t *h = hist_alloc();
      for(int s = 0; s < S; s++) {
        double v = latency();
        hist_insert(h, v, 1);
        wl.exact[wl.nexact++] = v;
      }
      wl.shards[r * W + w] = h;
    }
    for(int d = 0; d < D; d++) {
      double v = latency();
      wl.direct[r * D + d] = v;
      wl.exact[wl.nexact++] = v;
    }
  }
}

/* order: 0 = arrival order one by one, 1 = reversed one by one, 2 = batches of 8,
 * 3 = shards of a round pre-combined, then merged once */
static histogram_t *aggregate(int order, double *cpu) {
  histogram_t *agg = hist_fast_alloc();
  double spent = 0;
  for(int r = 0; r < R; r++) {
    histogram_t **sh = wl.shards + (size_t)r * W;
    double t0 = cpu_now();
    for(int d = 0; d < D / 2; d++) hist_insert(agg, wl.direct[r * D + d], 1);
    if(order == 3) {
      histogram_t *tmp = hist_alloc();
      hist_accumulate(tmp, (const histogram_t * const *)sh, W);
      hist_accumulate(agg, (const histogram_t * const *)&tmp, 1);
      hist_free(tmp);
    } else if(order == 2) {
      for(int w = 0; w < W; w += 8) {
        int n = (W - w < 8) ? W - w : 8;
        hist_accumulate(agg, (const histogram_t * const *)(sh + w), n);
      }
    } else {
      for(int w = 0; w < W; w++) {
        int k = order == 1 ? W - 1 - w : w;
        hist_accumulate(agg, (const histogram_t * const *)&sh[k], 1);
      }
    }
    for(int d = D / 2; d < D; d++) hist_insert(agg, wl.direct[r * D + d], 1);
    spent += cpu_now() - t0;
  }
  if(cpu) *cpu = spent;
  return agg;
}

static histogram_t *reference(void) {
  histogram_t *ref = hist_alloc();
  for(long i = 0; i < wl.nexact; i++) hist_insert(ref, wl.exact[i], 1);
  return ref;
}

static int bucket_diff(const histogram_t *a, const histogram_t *b) {
  int na = hist_bucket_count(a), nb = hist_bucket_count(b), bad = 0;
  int n = na > nb ? na : nb;
  for(int i = 0; i < n; i++) {
    double ba = 0, bb = 0;
    uint64_t ca = 0, cb = 0;
    if(i < na) hist_bucket_idx(a, i, &ba, &ca);
    if(i < nb) hist_bucket_idx(b, i, &bb, &cb);
    if(i >= na || i >= nb || ba != bb || ca != cb) bad++;
  }
  return bad;
}

static int cmpd(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

static void report_quantiles(const histogram_t *agg, const histogram_t *ref) {
  static const double q[] = { 0.5, 0.9, 0.99, 0.999 };
  double qa[4], qr[4];
  double *sorted = malloc(sizeof(double) * wl.nexact);
  memcpy(sorted, wl.exact, sizeof(double) * wl.nexact);
  qsort(sorted, wl.nexact, sizeof(double), cmpd);
  hist_approx_quantile(agg, q, 4, qa);
  hist_approx_quantile(ref, q, 4, qr);
  printf("   q        exact          aggregate      direct-hist    agg rel.err  in exact bucket\n");
  for(int i = 0; i < 4; i++) {
    long k = (long)ceil(q[i] * wl.nexact) - 1;
    if(k < 0) k = 0;
    double ex = sorted[k];
    double lo = hist_bucket_to_double(double_to_hist_bucket(ex));
    double hi = lo + hist_bucket_to_double_bin_width(double_to_hist_bucket(ex));
    printf("   %-6.3f %-14.6g %-14.6g %-14.6g %+.5f     %s\n", q[i], ex, qa[i], qr[i],
           (qa[i] - ex) / ex, (qa[i] >= lo && qa[i] < hi) ? "yes" : "NO");
  }
  free(sorted);
}

static void scenario_merge(void) {
  double cpu;
  histogram_t *agg = aggregate(0, &cpu);
  histogram_t *ref = reference();
  printf("== merge %d rounds x %d shards x %d samples, +%d direct samples per round\n", R, W, S, D);
  printf("aggregate buckets %d, direct-hist buckets %d, mismatching buckets %d\n",
         hist_bucket_count(agg), hist_bucket_count(ref), bucket_diff(agg, ref));
  printf("sample count: aggregate %" PRIu64 ", raw samples %ld\n", hist_sample_count(agg), wl.nexact);
  report_quantiles(agg, ref);
  hist_free(agg);
  hist_free(ref);
}

static void scenario_order(void) {
  histogram_t *a = aggregate(0, NULL);
  histogram_t *b = aggregate(1, NULL);
  histogram_t *c = aggregate(2, NULL);
  histogram_t *d = aggregate(3, NULL);
  printf("== same shards, different merge order / grouping\n");
  printf("arrival vs reversed: %d mismatching buckets\n", bucket_diff(a, b));
  printf("arrival vs batches of 8: %d mismatching buckets\n", bucket_diff(a, c));
  printf("arrival vs per-round pre-combined: %d mismatching buckets\n", bucket_diff(a, d));
  hist_free(d);
  hist_free(a);
  hist_free(b);
  hist_free(c);
}

static void scenario_restore(void) {
  /* the standby has been aggregating an older window in its own object */
  histogram_t *standby = hist_fast_alloc();
  rng_state = SEED ^ 0x9e3779b97f4a7c15ULL;
  for(int i = 0; i < 20000; i++) hist_insert(standby, latency() * 3.0, 1);

  /* primary checkpoints the first half of the rounds */
  int half = R / 2;
  histogram_t *primary = hist_fast_alloc();
  for(int r = 0; r < half; r++) {
    for(int d = 0; d < D / 2; d++) hist_insert(primary, wl.direct[r * D + d], 1);
    hist_accumulate(primary, (const histogram_t * const *)(wl.shards + (size_t)r * W), W);
    for(int d = D / 2; d < D; d++) hist_insert(primary, wl.direct[r * D + d], 1);
  }
  ssize_t len = hist_serialize_estimate(primary);
  void *buf = malloc(len);
  hist_serialize(primary, buf, len);

  printf("== checkpoint after %d rounds, restored on standby, standby keeps recording\n", half);
  fflush(stdout);
  pid_t pid = fork();
  if(pid == 0) {
    hist_deserialize(standby, buf, len);
    histogram_t *expect = hist_clone(primary);
    for(int r = half; r < R; r++) {
      for(int d = 0; d < D; d++) {
        hist_insert(standby, wl.direct[r * D + d], 1);
        hist_insert(expect, wl.direct[r * D + d], 1);
      }
    }
    printf("standby vs expected: %d mismatching buckets, count %" PRIu64 " vs %" PRIu64 "\n",
           bucket_diff(standby, expect), hist_sample_count(standby), hist_sample_count(expect));
    fflush(stdout);
    _exit(0);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  if(WIFSIGNALED(status)) printf("standby crashed: signal %d (%s)\n", WTERMSIG(status), strsignal(WTERMSIG(status)));
  free(buf);
  hist_free(primary);
  hist_free(standby);
}

static void scenario_cpu(void) {
  double best = 1e9;
  for(int i = 0; i < 3; i++) {
    double cpu;
    histogram_t *agg = aggregate(0, &cpu);
    hist_free(agg);
    if(cpu < best) best = cpu;
  }
  printf("== merge + record CPU (best of 3): %.2f ms total, %.3f us per merged shard\n",
         best * 1e3, best * 1e6 / ((double)R * W));
}

int main(int argc, char **argv) {
  if(argc > 1) R = atoi(argv[1]);
  if(argc > 2) W = atoi(argv[2]);
  if(argc > 3) S = atoi(argv[3]);
  if(argc > 4) SEED = strtoull(argv[4], NULL, 10);
  if(R < 2 || W < 1 || S < 1) {
    fprintf(stderr, "usage: %s [rounds>=2] [shards>=1] [samples>=1] [seed]\n", argv[0]);
    return 2;
  }
  build_workload();
  scenario_merge();
  scenario_order();
  scenario_restore();
  scenario_cpu();
  return 0;
}
