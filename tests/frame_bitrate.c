/*
 * tests/frame_bitrate.c
 *
 * Tests for the default-off kvz_config.frame_bitrate switch and the
 * per-picture kvz_picture.rc_bitrate continuous bitrate control.
 *
 * This file is linked together with task_support/driver.c (which provides
 * main()) and libkvazaar.a. It registers the credit / pipeline / compat
 * case groups through task_cases[] / task_case_count and contains no main.
 */

#include "task_support/check.h"

#include "kvazaar.h"
#include "frame_bitrate.h"
#include "kvazaar_internal.h"
#include "encoderstate.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FB_W 128
#define FB_H 128
#define FB_FPS_NUM 30000
#define FB_FPS_DEN 1001

#define FNV_OFFSET UINT64_C(14695981039346656037)
#define FNV_PRIME   UINT64_C(1099511628211)

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static const kvz_api *fb_api(void)
{
  static const kvz_api *api;
  if (!api) api = kvz_api_get(8);
  return api;
}

static void fnv_fold(uint64_t *hash, unsigned value)
{
  *hash ^= value;
  *hash *= FNV_PRIME;
}

/* Programmatic moving texture followed by an identical static segment. */
static void fill_frame(kvz_picture *in, int n, int static_start)
{
  const int W = in->width;
  const int H = in->height;
  const int phase = (n >= static_start) ? static_start : n;

  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      int v = (x * 7 + y * 11 + (x * y) % 31 + phase * 19 +
               (phase % 3) * (x ^ y)) & 255;
      int bx = (phase * 5) % (W - 40);
      int by = (phase * 3) % (H - 40);
      if (x >= bx && x < bx + 40 && y >= by && y < by + 40) {
        v = (v + 128) & 255;
      }
      in->y[y * in->stride + x] = (kvz_pixel)v;
    }
  }
  for (int y = 0; y < H / 2; ++y) {
    for (int x = 0; x < W / 2; ++x) {
      in->u[y * (in->stride / 2) + x] =
        (kvz_pixel)((80 + x * 3 + phase * 9 + y) & 255);
      in->v[y * (in->stride / 2) + x] =
        (kvz_pixel)((160 + y * 2 + phase * 5 + x) & 255);
    }
  }
}

typedef struct {
  uint32_t bytes;
  uint32_t chunk_sum;
  int qp;
  double frame_lambda;
  int poc;
  int64_t pts;
  int32_t rc_bitrate;
  uint32_t feedback_frames;
  uint64_t earned_bits;
  uint64_t actual_bits;
  double target_bits;
  uint64_t stream_hash;
  uint64_t recon_hash;
} fb_out_rec_t;

typedef struct {
  fb_out_rec_t *v;
  size_t n;
  size_t cap;
} fb_out_list_t;

static void out_list_append(fb_out_list_t *list, const fb_out_rec_t *rec)
{
  if (list->n == list->cap) {
    size_t cap = list->cap ? list->cap * 2 : 16;
    fb_out_rec_t *p = realloc(list->v, cap * sizeof(*p));
    if (!p) return;
    list->v = p;
    list->cap = cap;
  }
  list->v[list->n++] = *rec;
}

static void out_list_free(fb_out_list_t *list)
{
  free(list->v);
  list->v = NULL;
  list->n = list->cap = 0;
}

/* Read the frame-level lambda the encoder state used for poc. Test-only
 * introspection of the statically linked library internals. */
static double read_frame_lambda(kvz_encoder *enc, int poc)
{
  if (!enc) return 0.0;
  for (unsigned i = 0; i < enc->num_encoder_states; ++i) {
    encoder_state_t *s = &enc->states[i];
    if (s->frame && s->frame->num == poc) return s->frame->lambda;
  }
  return 0.0;
}

/*
 * One encoder_encode call. Returns:
 *   1  -> one output AU was recorded
 *   0  -> no output yet (or drain complete with bytes==0)
 *  -1  -> encoder_encode returned 0 (e.g. negative rc_bitrate)
 */
static int pump_one(const kvz_api *api, kvz_encoder *enc,
                    kvz_picture *in, fb_out_list_t *outs)
{
  kvz_data_chunk *chunks = NULL;
  uint32_t bytes = 0;
  kvz_picture *rec = NULL;
  kvz_picture *src = NULL;
  kvz_frame_info info;

  int ret = api->encoder_encode(enc, in, &chunks, &bytes, &rec, &src, &info);
  if (!ret) {
    if (chunks) api->chunk_free(chunks);
    if (rec) api->picture_free(rec);
    if (src) api->picture_free(src);
    return -1;
  }

  if (bytes) {
    fb_out_rec_t r;
    memset(&r, 0, sizeof(r));
    r.bytes = bytes;
    r.qp = info.qp;
    r.poc = info.poc;
    r.pts = src ? src->pts : info.poc;
    r.rc_bitrate = info.rc_bitrate;
    r.feedback_frames = info.rc_feedback_frames;
    r.earned_bits = info.rc_earned_bits;
    r.actual_bits = info.rc_actual_bits;
    r.target_bits = info.rc_target_bits;
    r.frame_lambda = read_frame_lambda(enc, info.poc);

    uint64_t sh = FNV_OFFSET;
    uint32_t sum = 0;
    for (kvz_data_chunk *p = chunks; p; p = p->next) {
      sum += p->len;
      for (uint32_t j = 0; j < p->len; ++j) fnv_fold(&sh, p->data[j]);
    }
    r.chunk_sum = sum;
    r.stream_hash = sh;

    uint64_t rh = FNV_OFFSET;
    if (rec) {
      for (int y = 0; y < FB_H; ++y)
        for (int x = 0; x < FB_W; ++x)
          fnv_fold(&rh, rec->y[y * rec->stride + x]);
      for (int y = 0; y < FB_H / 2; ++y) {
        for (int x = 0; x < FB_W / 2; ++x) {
          fnv_fold(&rh, rec->u[y * (rec->stride / 2) + x]);
          fnv_fold(&rh, rec->v[y * (rec->stride / 2) + x]);
        }
      }
    }
    r.recon_hash = rh;

    out_list_append(outs, &r);
  }

  if (chunks) api->chunk_free(chunks);
  if (rec) api->picture_free(rec);
  if (src) api->picture_free(src);
  return bytes ? 1 : 0;
}

/* Build the standard test config. fbn != 0 enables frame-bitrate mode with
 * the exact supported subset exercised by the feature. */
static kvz_config *make_config(const kvz_api *api, int owf, int wpp,
                               int threads, int bitrate, int qp, int fbn)
{
  kvz_config *c = api->config_alloc();
  if (!c || !api->config_init(c)) return NULL;
  c->enable_logging_output = 0;
  if (!api->config_parse(c, "preset", "ultrafast")) goto fail;
  if (!api->config_parse(c, "gop", "0")) goto fail;
  if (fbn && !api->config_parse(c, "frame-bitrate", "1")) goto fail;

  c->width = FB_W;
  c->height = FB_H;
  c->framerate_num = FB_FPS_NUM;
  c->framerate_denom = FB_FPS_DEN;
  c->framerate = (double)FB_FPS_NUM / FB_FPS_DEN;
  c->target_bitrate = bitrate;
  c->qp = qp;
  c->threads = threads;
  c->owf = owf;
  c->wpp = wpp;
  c->cpuid = 0;
  c->add_encoder_info = 0;
  c->intra_period = 0;
  c->intra_bit_allocation = 0;
  c->vaq = 0;
  c->roi.file_path = NULL;
  c->rc_algorithm = bitrate > 0 ? KVZ_LAMBDA : KVZ_NO_RC;
  return c;

fail:
  api->config_destroy(c);
  return NULL;
}

/* Feed nframes fresh pictures (commands may be NULL) and drain all outputs.
 * same_pts >= 0 forces every PTS to that value; otherwise PTS = frame index.
 * Returns 0 on success. */
static int collect_sequence(const kvz_api *api, kvz_encoder *enc, int nframes,
                            const int32_t *cmds, int same_pts,
                            int static_start, fb_out_list_t *outs)
{
  for (int n = 0; n < nframes; ++n) {
    kvz_picture *in = api->picture_alloc(FB_W, FB_H);
    if (!in) return -1;
    fill_frame(in, n, static_start);
    in->pts = (same_pts >= 0) ? (int64_t)same_pts : (int64_t)n;
    if (cmds) in->rc_bitrate = cmds[n];
    int pr = pump_one(api, enc, in, outs);
    api->picture_free(in);
    if (pr < 0) return -2;
  }
  for (;;) {
    int pr = pump_one(api, enc, NULL, outs);
    if (pr < 0) return -3;
    if (pr == 0) break;
  }
  return 0;
}

/* Independent reference of the resolved per-frame rates. */
static void resolve_rates(const int32_t *cmds, int n, int base, int32_t *rate)
{
  int32_t cur = base;
  for (int i = 0; i < n; ++i) {
    if (cmds && cmds[i] > 0) cur = cmds[i];
    /* cmd == 0 inherits; negative commands are not used in valid runs */
    rate[i] = cur;
  }
}

static uint64_t ref_earned_prefix(const int32_t *rate, int m)
{
  uint64_t numerator = 0;
  for (int i = 0; i < m; ++i) {
    numerator += (uint64_t)rate[i] * (uint64_t)FB_FPS_DEN;
  }
  return numerator / (uint64_t)FB_FPS_NUM;
}

static double ref_target(double q, uint64_t E, uint64_t A)
{
  double t = q + ((double)E - (double)A) / 40.0;
  return t < 200.0 ? 200.0 : t;
}

/* Verify every returned diagnostic against the independent arithmetic and
 * the actual ordered Annex-B byte costs. */
static int check_diagnostics(const fb_out_list_t *outs, const int32_t *cmds,
                              int nframes, int base_rate, int owf,
                              const char *tag)
{
  int32_t rate[128];
  TASK_CHECK(nframes <= 128);
  resolve_rates(cmds, nframes, base_rate, rate);
  TASK_CHECK(outs->n == (size_t)nframes);

  uint64_t settled_bytes[128];
  for (int k = 0; k < nframes; ++k) settled_bytes[k] = outs->v[k].bytes;

  for (int k = 0; k < nframes; ++k) {
    int m = k - owf;
    if (m < 0) m = 0;

    uint64_t E = ref_earned_prefix(rate, m);
    uint64_t A = 0;
    for (int i = 0; i < m; ++i) A += settled_bytes[i] * 8ULL;

    double q = (double)rate[k] * (double)FB_FPS_DEN / (double)FB_FPS_NUM;
    double T = ref_target(q, E, A);

    const fb_out_rec_t *o = &outs->v[k];
    TASK_CHECK(o->poc == k);
    TASK_CHECK(o->rc_bitrate == rate[k]);
    TASK_CHECK((int)o->feedback_frames == m);
    TASK_CHECK(o->earned_bits == E);
    TASK_CHECK(o->actual_bits == A);
    TASK_CHECK(fabs(o->target_bits - T) <= 1e-6 * (1.0 + fabs(T)));
    TASK_CHECK(o->chunk_sum == o->bytes);
    TASK_CHECK(o->bytes > 0);

    printf("  [%s] k=%d pts=%lld bytes=%u qp=%d lambda=%.3f r=%d m=%d "
           "E=%llu A=%llu T=%.3f recon=%016llx\n",
           tag, k, (long long)o->pts, o->bytes, o->qp, o->frame_lambda,
           o->rc_bitrate, (int)o->feedback_frames,
           (unsigned long long)o->earned_bits,
           (unsigned long long)o->actual_bits, o->target_bits,
           (unsigned long long)o->recon_hash);
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* credit group: pure accounting math                                  */
/* ------------------------------------------------------------------ */

static int case_credit_fractional_targets(void)
{
  /* 30000/1001 is the classic ~29.97 fps rational rate. */
  TASK_CHECK(kvz_fbr_frontier(0, 0) == 0);
  TASK_CHECK(kvz_fbr_frontier(5, 0) == 5);
  TASK_CHECK(kvz_fbr_frontier(2, 2) == 0);
  TASK_CHECK(kvz_fbr_frontier(3, 2) == 1);
  TASK_CHECK(kvz_fbr_frontier(10, 2) == 8);

  double q_big = kvz_fbr_nominal_q(100000, FB_FPS_NUM, FB_FPS_DEN);
  TASK_CHECK(fabs(q_big - 100000.0 * 1001.0 / 30000.0) < 1e-9);
  TASK_CHECK(fabs(q_big - 3336.6666666667) < 1e-6);
  TASK_CHECK(q_big != floor(q_big)); /* non-integer per-frame target */

  TASK_CHECK(kvz_fbr_nominal_q(30000, FB_FPS_NUM, FB_FPS_DEN) == 1001.0);

  /* 200-bit floor for tiny rates and negative corrections. */
  TASK_CHECK(kvz_fbr_correct_target(kvz_fbr_nominal_q(100, FB_FPS_NUM,
                                                     FB_FPS_DEN), 0, 0) == 200.0);
  TASK_CHECK(kvz_fbr_correct_target(kvz_fbr_nominal_q(1, FB_FPS_NUM,
                                                     FB_FPS_DEN), 0, 0) == 200.0);
  TASK_CHECK(kvz_fbr_correct_target(1000.0, 5000, 4000) == 1025.0);
  TASK_CHECK(kvz_fbr_correct_target(1000.0, 0, 10000) == 750.0);
  TASK_CHECK(kvz_fbr_correct_target(10.0, 0, 1000000) == 200.0);

  /* Rational prefix helper matches the single-division reference. */
  int32_t rates[4] = { 30000, 100000, 60000, 1 };
  TASK_CHECK(kvz_fbr_earned_prefix(rates, 4, FB_FPS_DEN, FB_FPS_NUM) ==
             (uint64_t)((int64_t)(30000 + 100000 + 60000 + 1) * 1001 / 30000));
  return 0;
}

static int case_credit_rational_prefix_remainder(void)
{
  /* r=7 bits/s at 30000/1001 gives q = 7007/30000 < 1 bit per frame, so
   * rounding each frame to an integer would accumulate zero; the rational
   * prefix must preserve the long-sequence remainder. */
  enum { N = 30000 };
  int32_t *rates = calloc((size_t)N, sizeof(int32_t));
  TASK_CHECK(rates != NULL);
  for (int i = 0; i < N; ++i) rates[i] = 7;

  int rounded_sum = 0;
  for (int i = 0; i < N; ++i) {
    double q = kvz_fbr_nominal_q(rates[i], FB_FPS_NUM, FB_FPS_DEN);
    rounded_sum += (int)floor(q);
  }
  TASK_CHECK(rounded_sum == 0);

  int ms[] = { 1, 7, 100, 1000, 12345, 30000 };
  for (size_t t = 0; t < sizeof(ms) / sizeof(ms[0]); ++t) {
    int m = ms[t];
    uint64_t got = kvz_fbr_earned_prefix(rates, (size_t)m, FB_FPS_DEN,
                                         FB_FPS_NUM);
    uint64_t want = (uint64_t)((uint64_t)m * 7 * 1001 / 30000);
    TASK_CHECK(got == want);
  }
  TASK_CHECK(kvz_fbr_earned_prefix(rates, N, FB_FPS_DEN, FB_FPS_NUM) == 7007);
  free(rates);

  /* Mixed-rate prefix must not use the newest rate for all history. */
  int32_t mixed[10] = { 100000,100000,100000,100000,100000,
                        50000,50000,50000,50000,50000 };
  uint64_t e10 = kvz_fbr_earned_prefix(mixed, 10, FB_FPS_DEN, FB_FPS_NUM);
  TASK_CHECK(e10 == 25025);
  uint64_t all_new = (uint64_t)10 * 50000 * 1001 / 30000;
  uint64_t all_old = (uint64_t)10 * 100000 * 1001 / 30000;
  TASK_CHECK(e10 != all_new);
  TASK_CHECK(e10 != all_old);
  printf("  [credit] mixed prefix E10=%llu (new-rate-recompute=%llu, "
         "old-rate-recompute=%llu)\n",
         (unsigned long long)e10, (unsigned long long)all_new,
         (unsigned long long)all_old);
  return 0;
}

static int case_credit_switch_debt_distinction(void)
{
  const kvz_api *api = fb_api();
  kvz_config *c = api->config_alloc();
  TASK_CHECK(c != NULL && api->config_init(c));
  c->framerate_num = FB_FPS_NUM;
  c->framerate_denom = FB_FPS_DEN;
  c->target_bitrate = 100000;
  c->frame_bitrate = 1;

  kvz_frame_bitrate *fbr = kvz_fbr_create(c, 0);
  TASK_CHECK(fbr != NULL);

  /* First frame with cmd=0 inherits the config target bitrate. */
  int32_t bound = -1;
  TASK_CHECK(kvz_fbr_accept(fbr, 0, &bound) == 1);
  TASK_CHECK(bound == 100000);

  /* A negative command is rejected without changing inherited state. */
  TASK_CHECK(kvz_fbr_accept(fbr, -123, &bound) == 0);
  TASK_CHECK(kvz_fbr_accept(fbr, 0, &bound) == 1);
  TASK_CHECK(bound == 100000);

  /* Restart a clean controller for the distinguished switch scenario. */
  kvz_fbr_destroy(fbr);
  fbr = kvz_fbr_create(c, 0);
  TASK_CHECK(fbr != NULL);

  const int32_t cmd[8] = { 100000, 0, 0, 0, 40000, 0, 0, 0 };
  const uint32_t bytes[8] = { 420, 410, 400, 430, 170, 160, 165, 175 };
  int32_t rate[8];
  resolve_rates(cmd, 8, 100000, rate);
  TASK_CHECK(rate[0] == 100000 && rate[3] == 100000);
  TASK_CHECK(rate[4] == 40000 && rate[7] == 40000);

  for (int n = 0; n < 8; ++n) {
    int32_t r = 0;
    TASK_CHECK(kvz_fbr_accept(fbr, cmd[n], &r) == 1);
    TASK_CHECK(r == rate[n]);

    kvz_fbr_diag d;
    TASK_CHECK(kvz_fbr_frame_target(fbr, n, &d) == 1);

    int m = n; /* owf=0 */
    uint64_t E = ref_earned_prefix(rate, m);
    uint64_t A = 0;
    for (int i = 0; i < n; ++i) A += (uint64_t)bytes[i] * 8ULL;
    double qn = (double)rate[n] * FB_FPS_DEN / FB_FPS_NUM;
    double T = ref_target(qn, E, A);

    TASK_CHECK(d.rc_bitrate == rate[n]);
    TASK_CHECK((int)d.feedback_frames == m);
    TASK_CHECK(d.earned_bits == E);
    TASK_CHECK(d.actual_bits == A);
    TASK_CHECK(fabs(d.target_bits - T) < 1e-6 * (1.0 + fabs(T)));

    /* Settle this frame's real AU cost after its target was computed. */
    kvz_fbr_set_actual_bytes(fbr, n, bytes[n]);
  }

  /* Explicit distinguishing constants:
   * At n=6 the frontier m=6 covers rates of frames 0..5 = four 100k frames
   * and two 40k frames. Correct rational prefix E6 = 16016.
   * Recomputing ALL history with the new 40k rate would give 8008.
   * Clearing the debt/prefix at the switch would lose the old-rate prefix
   * (e.g. E4 would no longer be 13346). */
  kvz_fbr_diag d4, d6;
  TASK_CHECK(kvz_fbr_frame_target(fbr, 4, &d4) == 1);
  TASK_CHECK(d4.earned_bits == 13346);
  TASK_CHECK(kvz_fbr_frame_target(fbr, 6, &d6) == 1);
  TASK_CHECK(d6.earned_bits == 16016);
  TASK_CHECK(d6.earned_bits != 8008);
  TASK_CHECK(d6.earned_bits != (uint64_t)2 * 40000 * 1001 / 30000);
  /* A6 uses the genuine accumulated actual cost, no reset at the switch. */
  TASK_CHECK(d6.actual_bits ==
             (uint64_t)(420 + 410 + 400 + 430 + 170 + 160) * 8);
  TASK_CHECK(fabs(d6.target_bits - 1337.0666667) < 1e-3);
  printf("  [credit] DISTINCTION E4=%llu E6=%llu A6=%llu T6=%.3f "
         "(new-rate-history would be 8008, switch-reset would drop E4)\n",
         (unsigned long long)d4.earned_bits,
         (unsigned long long)d6.earned_bits,
         (unsigned long long)d6.actual_bits, d6.target_bits);

  kvz_fbr_destroy(fbr);
  api->config_destroy(c);
  return 0;
}

/* ------------------------------------------------------------------ */
/* pipeline group: real encodes                                        */
/* ------------------------------------------------------------------ */

static int case_pipeline_dynamic_rates_owf0(void)
{
  const kvz_api *api = fb_api();
  enum { N = 32 };
  static const int32_t cmd[N] = {
    160000, 0, 0, 0, 0, 0, 0, 0,   /* n0..7  high 160k */
    50000, 0, 0, 0, 0, 0, 0, 0,    /* n8..15 low  50k */
    120000, 0, 0, 0, 0, 0, 0, 0,   /* n16..23 mid 120k */
    40000, 0, 0, 0, 0, 0, 0, 0     /* n24..31 low  40k (static part) */
  };

  kvz_config *c = make_config(api, 0, 0, 2, 120000, 28, 1);
  TASK_CHECK(c != NULL);
  kvz_encoder *enc = api->encoder_open(c);
  TASK_CHECK(enc != NULL);
  api->config_destroy(c);

  fb_out_list_t outs = { 0 };
  TASK_CHECK(collect_sequence(api, enc, N, cmd, -1, 20, &outs) == 0);
  api->encoder_close(enc);
  /* Every diagnostic (r, m, E_m, A_m, T_n) is checked against the
   * independent rational arithmetic and the ordered Annex-B byte costs. */
  TASK_CHECK(check_diagnostics(&outs, cmd, N, 120000, 0, "dyn-owf0") == 0);

  /* The schedule really drives the production chain: early frames use a
   * wide QP/lambda range and the low-rate segments reach the 200-bit
   * floor / QP clip instead of staying at the fixed QP 28. */
  int saw_varied_qp = 0, saw_floor = 0;
  for (int k = 0; k < N; ++k) {
    if (outs.v[k].qp != outs.v[0].qp) saw_varied_qp = 1;
    if (outs.v[k].target_bits <= 200.0 + 1e-9) saw_floor = 1;
  }
  TASK_CHECK(saw_varied_qp);
  TASK_CHECK(saw_floor);
  uint64_t total_bytes = 0;
  int qp_min = 52, qp_max = -1;
  for (int k = 0; k < N; ++k) {
    total_bytes += outs.v[k].bytes;
    if (outs.v[k].qp < qp_min) qp_min = outs.v[k].qp;
    if (outs.v[k].qp > qp_max) qp_max = outs.v[k].qp;
  }
  printf("  [pipeline] dynamic owf0 %d-frame encode verified: "
         "bytes_total=%llu qp_range=%d..%d\n",
         N, (unsigned long long)total_bytes, qp_min, qp_max);

  out_list_free(&outs);
  return 0;
}

/*
 * Matched-history switch experiment: two encoders are fed identical
 * pictures and identical rate commands until switch_at; only the command at
 * the switch frame differs (high vs low). The pre-switch prefixes E_s/A_s
 * are therefore identical and deterministic, so any difference at the
 * switch frame is caused by the new rate entering the lambda/QP chain.
 */
static int run_matched_switch(const kvz_api *api, int owf, int wpp,
                              int switch_at, int high_rate, int low_rate,
                              fb_out_list_t *oh, fb_out_list_t *ol)
{
  enum { EXTRA = 5 };
  const int n = switch_at + EXTRA;
  int32_t cmd_h[16], cmd_l[16];
  TASK_CHECK(n <= 16);
  for (int i = 0; i < n; ++i) { cmd_h[i] = 0; cmd_l[i] = 0; }
  cmd_h[0] = 120000;
  cmd_l[0] = 120000;
  cmd_h[switch_at] = high_rate;
  cmd_l[switch_at] = low_rate;

  kvz_config *ch = make_config(api, owf, wpp, 2, 120000, 28, 1);
  kvz_config *cl = make_config(api, owf, wpp, 2, 120000, 28, 1);
  if (!ch || !cl) return -1;
  kvz_encoder *eh = api->encoder_open(ch);
  kvz_encoder *el = api->encoder_open(cl);
  if (!eh || !el) return -2;
  api->config_destroy(ch);
  api->config_destroy(cl);

  if (collect_sequence(api, eh, n, cmd_h, -1, 99, oh) != 0) return -3;
  if (collect_sequence(api, el, n, cmd_l, -1, 99, ol) != 0) return -4;
  api->encoder_close(eh);
  api->encoder_close(el);
  return 0;
}

static int case_pipeline_switch_effect_matched_history(void)
{
  const kvz_api *api = fb_api();
  fb_out_list_t high = { 0 }, low = { 0 };
  TASK_CHECK(run_matched_switch(api, 0, 0, 3, 300000, 20000, &high, &low) == 0);
  TASK_CHECK(high.n == low.n && high.n == 8);

  /* Shared history must encode identically in the two instances. */
  for (int k = 0; k < 3; ++k) {
    TASK_CHECK(high.v[k].bytes == low.v[k].bytes);
    TASK_CHECK(high.v[k].stream_hash == low.v[k].stream_hash);
    TASK_CHECK(high.v[k].recon_hash == low.v[k].recon_hash);
    TASK_CHECK(high.v[k].qp == low.v[k].qp);
  }

  const fb_out_rec_t *hs = &high.v[3];
  const fb_out_rec_t *ls = &low.v[3];
  printf("  [pipeline] matched switch at k=3: HIGH r=%d qp=%d lambda=%.2f "
         "bytes=%u T=%.1f recon=%016llx | LOW r=%d qp=%d lambda=%.2f "
         "bytes=%u T=%.1f recon=%016llx\n",
         hs->rc_bitrate, hs->qp, hs->frame_lambda, hs->bytes, hs->target_bits,
         (unsigned long long)hs->recon_hash,
         ls->rc_bitrate, ls->qp, ls->frame_lambda, ls->bytes, ls->target_bits,
         (unsigned long long)ls->recon_hash);

  /* The rate change must move the production quantization choice at the
   * switch frame and change the reconstruction. */
  TASK_CHECK(hs->rc_bitrate == 300000 && ls->rc_bitrate == 20000);
  TASK_CHECK(ls->qp - hs->qp >= 8);
  TASK_CHECK(hs->qp <= 36);
  TASK_CHECK(ls->frame_lambda > hs->frame_lambda * 2.0 || ls->qp == 51);
  TASK_CHECK(hs->recon_hash != ls->recon_hash);
  TASK_CHECK(hs->bytes > ls->bytes);

  /* The effect persists into the inherited frames after the switch. */
  int recon_diff = 0, qp_low_higher = 0;
  for (int k = 4; k < 8; ++k) {
    if (high.v[k].recon_hash != low.v[k].recon_hash) ++recon_diff;
    if (low.v[k].qp >= high.v[k].qp) ++qp_low_higher;
  }
  TASK_CHECK(recon_diff >= 3);
  TASK_CHECK(qp_low_higher >= 3);
  printf("  [pipeline] switch effect persists: recon_diff_frames=%d/4, "
         "low-qp>=high-qp frames=%d/4\n", recon_diff, qp_low_higher);

  out_list_free(&high);
  out_list_free(&low);
  return 0;
}

static int case_pipeline_owf2_wpp_ring(void)
{
  const kvz_api *api = fb_api();
  enum { N = 40 }; /* ring of owf+1=3 states is reused many times */
  int32_t cmd[N];
  for (int n = 0; n < N; ++n) cmd[n] = 0;
  cmd[0] = 120000;    /* n0..9   120k (n0 sets, rest inherit) */
  cmd[10] = 70000;    /* n10..24 70k */
  cmd[25] = 180000;   /* n25..39 180k */

  kvz_config *c = make_config(api, 2, 1, 2, 120000, 28, 1);
  TASK_CHECK(c != NULL);
  TASK_CHECK(c->owf == 2 && c->wpp == 1 && c->threads == 2);
  kvz_encoder *enc = api->encoder_open(c);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(enc->control->cfg.owf == 2 && enc->control->cfg.wpp == 1);
  api->config_destroy(c);

  fb_out_list_t outs = { 0 };
  TASK_CHECK(collect_sequence(api, enc, N, cmd, -1, 20, &outs) == 0);
  api->encoder_close(enc);

  TASK_CHECK(outs.n == (size_t)N);
  /* First frames exercise the frontier before the ring wraps. */
  TASK_CHECK(outs.v[0].feedback_frames == 0);
  TASK_CHECK(outs.v[1].feedback_frames == 0);
  TASK_CHECK(outs.v[2].feedback_frames == 0);
  TASK_CHECK(outs.v[3].feedback_frames == 1);
  TASK_CHECK(outs.v[3].actual_bits == outs.v[0].bytes * 8ULL);
  TASK_CHECK(outs.v[4].feedback_frames == 2);
  TASK_CHECK(outs.v[4].actual_bits ==
             (uint64_t)(outs.v[0].bytes + outs.v[1].bytes) * 8ULL);
  TASK_CHECK(check_diagnostics(&outs, cmd, N, 120000, 2, "owf2-wpp") == 0);
  printf("  [pipeline] OWF2/WPP ring reuse OK: %u outputs, frontier verified "
         "for all %d frames\n", (unsigned)outs.n, N);

  out_list_free(&outs);
  return 0;
}

static int case_pipeline_wpp_owf0(void)
{
  const kvz_api *api = fb_api();
  enum { N = 24 };
  int32_t cmd[N];
  for (int n = 0; n < N; ++n) {
    if (n == 0) cmd[n] = 100000;
    else if (n == 8) cmd[n] = 45000;
    else if (n == 16) cmd[n] = 140000;
    else cmd[n] = 0;
  }

  kvz_config *c = make_config(api, 0, 1, 2, 100000, 28, 1);
  TASK_CHECK(c != NULL && c->wpp == 1 && c->owf == 0);
  kvz_encoder *enc = api->encoder_open(c);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(enc->control->cfg.wpp == 1);
  api->config_destroy(c);

  fb_out_list_t outs = { 0 };
  TASK_CHECK(collect_sequence(api, enc, N, cmd, -1, 16, &outs) == 0);
  api->encoder_close(enc);
  TASK_CHECK(check_diagnostics(&outs, cmd, N, 100000, 0, "wpp-owf0") == 0);

  /* WPP path records real frame lambda/QP and produces non-identical
   * reconstructions across the rate segments. The crisp rate-effect
   * assertion lives in case_pipeline_switch_effect_matched_history. */
  int valid_lambda = 0, recon_variety = 0;
  uint64_t first_rh = outs.v[0].recon_hash;
  for (int k = 0; k < N; ++k) {
    if (outs.v[k].frame_lambda > 0.0 && outs.v[k].qp >= 0 &&
        outs.v[k].qp <= 51) valid_lambda = 1;
    if (outs.v[k].recon_hash != first_rh) ++recon_variety;
  }
  TASK_CHECK(valid_lambda);
  TASK_CHECK(recon_variety >= N - 2);
  printf("  [pipeline] WPP owf0 %d-frame encode verified: recon-varied=%d\n",
         N, recon_variety);

  out_list_free(&outs);
  return 0;
}

static int case_pipeline_same_pts_interleaved(void)
{
  const kvz_api *api = fb_api();
  enum { N = 24 };

  int32_t cmd_a[N], cmd_b[N];
  for (int n = 0; n < N; ++n) {
    cmd_a[n] = (n == 0) ? 90000 : (n == 10 ? 180000 : 0);
    cmd_b[n] = (n == 0) ? 200000 : (n == 12 ? 60000 : 0);
  }

  kvz_config *ca = make_config(api, 0, 0, 2, 100000, 28, 1);
  kvz_config *cb = make_config(api, 2, 1, 2, 200000, 28, 1);
  TASK_CHECK(ca != NULL && cb != NULL);
  kvz_encoder *ea = api->encoder_open(ca);
  kvz_encoder *eb = api->encoder_open(cb);
  TASK_CHECK(ea != NULL && eb != NULL);
  api->config_destroy(ca);
  api->config_destroy(cb);

  fb_out_list_t oa = { 0 }, ob = { 0 };

  /* Interleave feeds of the two independent instances; every picture uses
   * the same PTS (0) so identity must come from output order / POC. */
  for (int n = 0; n < N; ++n) {
    kvz_picture *pa = api->picture_alloc(FB_W, FB_H);
    kvz_picture *pb = api->picture_alloc(FB_W, FB_H);
    TASK_CHECK(pa != NULL && pb != NULL);
    fill_frame(pa, n, 16);
    fill_frame(pb, n, 16);
    pa->pts = 0;
    pb->pts = 0;
    pa->rc_bitrate = cmd_a[n];
    pb->rc_bitrate = cmd_b[n];

    TASK_CHECK(pump_one(api, ea, pa, &oa) >= 0);
    TASK_CHECK(pump_one(api, eb, pb, &ob) >= 0);
    api->picture_free(pa);
    api->picture_free(pb);
  }
  for (;;) {
    int ra = pump_one(api, ea, NULL, &oa);
    int rb = pump_one(api, eb, NULL, &ob);
    TASK_CHECK(ra >= 0 && rb >= 0);
    if (ra == 0 && rb == 0) break;
  }

  api->encoder_close(ea);
  api->encoder_close(eb);

  TASK_CHECK(oa.n == (size_t)N && ob.n == (size_t)N);
  TASK_CHECK(check_diagnostics(&oa, cmd_a, N, 100000, 0, "interleave-A") == 0);
  TASK_CHECK(check_diagnostics(&ob, cmd_b, N, 200000, 2, "interleave-B") == 0);

  for (int k = 0; k < N; ++k) {
    TASK_CHECK(oa.v[k].pts == 0 && ob.v[k].pts == 0);
    TASK_CHECK(oa.v[k].poc == k && ob.v[k].poc == k);
  }
  /* The two instances carry different schedules and must not share values. */
  int cross = 0;
  for (int k = 0; k < N; ++k) {
    if (oa.v[k].rc_bitrate == ob.v[k].rc_bitrate) ++cross;
  }
  printf("  [pipeline] interleaved same-PTS: A rate sequence and B rate "
         "sequence verified; equal-rate frames=%d\n", cross);
  TASK_CHECK(cross < N);

  out_list_free(&oa);
  out_list_free(&ob);
  return 0;
}

/* ------------------------------------------------------------------ */
/* compat group: validation, retry/flush, mode-off byte compatibility   */
/* ------------------------------------------------------------------ */

static int case_compat_open_rejects_unsupported(void)
{
  const kvz_api *api = fb_api();

  /* config_parse accepts frame-bitrate as a boolean switch. */
  kvz_config *c = api->config_alloc();
  TASK_CHECK(c != NULL && api->config_init(c));
  TASK_CHECK(api->config_parse(c, "frame-bitrate", "1"));
  TASK_CHECK(c->frame_bitrate == 1);
  TASK_CHECK(api->config_parse(c, "frame-bitrate", "0"));
  TASK_CHECK(c->frame_bitrate == 0);
  TASK_CHECK(api->config_parse(c, "frame-bitrate", "true"));
  TASK_CHECK(c->frame_bitrate == 1);
  TASK_CHECK(api->config_parse(c, "no-frame-bitrate", "true"));
  TASK_CHECK(c->frame_bitrate == 0);
  api->config_destroy(c);

  /* A fully supported configuration opens. */
  kvz_config *ok = make_config(api, 0, 0, 2, 100000, 28, 1);
  TASK_CHECK(ok != NULL);
  kvz_encoder *enc = api->encoder_open(ok);
  TASK_CHECK(enc != NULL);
  api->config_destroy(ok);
  api->encoder_close(enc);

  /* Every unsupported variation must fail at encoder_open. */
  struct { const char *name; int mut; } variants[] = {
    { "oba-rc",        1 },
    { "zero-bitrate",  2 },
    { "zero-fps-num",  3 },
    { "zero-fps-den",  4 },
    { "gop8",          5 },
    { "intra-alloc",   6 },
    { "vaq",           7 },
    { "roi-file",      8 },
    { "p444",          9 },
    { "interlaced",    10 },
  };
  for (size_t i = 0; i < sizeof(variants) / sizeof(variants[0]); ++i) {
    kvz_config *bad = make_config(api, 0, 0, 2, 100000, 28, 1);
    TASK_CHECK(bad != NULL);
    switch (variants[i].mut) {
      case 1: bad->rc_algorithm = KVZ_OBA; break;
      case 2: bad->target_bitrate = 0; bad->rc_algorithm = KVZ_LAMBDA; break;
      case 3: bad->framerate_num = 0; break;
      case 4: bad->framerate_denom = 0; break;
      case 5: bad->gop_len = 8; break;
      case 6: bad->intra_bit_allocation = 1; break;
      case 7: bad->vaq = 1; break;
      case 8: {
        char *roi_path = malloc(64);
        TASK_CHECK(roi_path != NULL);
        snprintf(roi_path, 64, "/nonexistent/frame_bitrate_roi.txt");
        bad->roi.file_path = roi_path; /* freed by config_destroy */
        break;
      }
      case 9: bad->chroma_format = KVZ_CSP_444;
              bad->input_format = KVZ_FORMAT_P444; break;
      case 10: bad->source_scan_type = KVZ_INTERLACING_TFF; break;
    }
    kvz_encoder *bad_enc = api->encoder_open(bad);
    printf("  [compat] unsupported config %-14s open=%s (expected NULL)\n",
           variants[i].name, bad_enc ? "OK(UNEXPECTED)" : "NULL");
    TASK_CHECK(bad_enc == NULL);
    api->config_destroy(bad);
  }
  return 0;
}

static int case_compat_negative_retry_flush(void)
{
  const kvz_api *api = fb_api();
  enum { N = 6 }; /* owf=2: last frames come out during flush */
  /* Frame 1 is the negative-then-retried picture handled explicitly below;
   * frames 2..5 use these commands (n3 sets 90000, others inherit). */
  static const int32_t cmd[N] = { 0, 75000, 0, 90000, 0, 0 };

  kvz_config *c = make_config(api, 2, 0, 2, 100000, 28, 1);
  TASK_CHECK(c != NULL);
  kvz_encoder *enc = api->encoder_open(c);
  TASK_CHECK(enc != NULL);
  api->config_destroy(c);

  fb_out_list_t outs = { 0 };

  /* Frame 0: cmd 0 inherits the config target 100000. */
  kvz_picture *f0 = api->picture_alloc(FB_W, FB_H);
  TASK_CHECK(f0 != NULL);
  fill_frame(f0, 0, 99);
  f0->pts = 0;
  f0->rc_bitrate = 0;
  TASK_CHECK(pump_one(api, enc, f0, &outs) >= 0);
  api->picture_free(f0);

  /* Frame 1 picture carries a negative command: encoder_encode must return
   * 0, clear all output pointers/length and leave the picture unconsumed. */
  kvz_picture *bad = api->picture_alloc(FB_W, FB_H);
  TASK_CHECK(bad != NULL);
  fill_frame(bad, 1, 99);
  bad->pts = 1;
  bad->rc_bitrate = -1;

  kvz_data_chunk *ch = (kvz_data_chunk *)(uintptr_t)0x1;
  uint32_t bytes = 0xDEADBEEFu;
  kvz_picture *rec = (kvz_picture *)(uintptr_t)0x2;
  kvz_picture *src = (kvz_picture *)(uintptr_t)0x3;
  kvz_frame_info info;
  memset(&info, 0xAB, sizeof(info));
  int ret = api->encoder_encode(enc, bad, &ch, &bytes, &rec, &src, &info);
  TASK_CHECK(ret == 0);
  TASK_CHECK(ch == NULL);
  TASK_CHECK(bytes == 0);
  TASK_CHECK(rec == NULL);
  TASK_CHECK(src == NULL);
  /* The failed call must not have changed the inherited rate: the next
   * accepted zero-command frame would still inherit 100000. We verify this
   * indirectly through the retried picture below and the final diagnostics. */

  /* Correct the SAME picture and retry: the positive command binds 75000
   * starting at this accepted input index (frame 1). */
  bad->rc_bitrate = 75000;
  TASK_CHECK(pump_one(api, enc, bad, &outs) >= 0);
  api->picture_free(bad);

  /* Frames 2..5 with inheritance / explicit change. */
  for (int n = 2; n < N; ++n) {
    kvz_picture *f = api->picture_alloc(FB_W, FB_H);
    TASK_CHECK(f != NULL);
    fill_frame(f, n, 99);
    f->pts = n;
    f->rc_bitrate = cmd[n]; /* n3 = 90000, others 0 */
    TASK_CHECK(pump_one(api, enc, f, &outs) >= 0);
    api->picture_free(f);
  }

  /* Flush with NULL until drained; NULL must not create new target income. */
  int flush_calls = 0;
  for (;;) {
    int pr = pump_one(api, enc, NULL, &outs);
    TASK_CHECK(pr >= 0);
    if (pr == 0) break;
    ++flush_calls;
    TASK_CHECK(flush_calls < 64);
  }
  /* One more NULL call on a drained encoder is a harmless no-output drain. */
  TASK_CHECK(pump_one(api, enc, NULL, &outs) == 0);

  api->encoder_close(enc);

  TASK_CHECK(outs.n == (size_t)N);
  /* Expected effective rates: n0 inherits base 100000; the retried frame n1
   * binds the corrected 75000; n2 inherits 75000; n3 sets 90000; n4/n5
   * inherit 90000. */
  static const int32_t want_rate[N] = { 100000, 75000, 75000, 90000, 90000, 90000 };
  for (int k = 0; k < N; ++k) {
    const fb_out_rec_t *o = &outs.v[k];
    TASK_CHECK(o->poc == k);
    TASK_CHECK(o->rc_bitrate == want_rate[k]);
    TASK_CHECK(o->bytes > 0);
    printf("  [compat] retry/flush frame k=%d poc=%d r=%d bytes=%u qp=%d "
           "m=%u E=%llu A=%llu T=%.3f\n",
           k, o->poc, o->rc_bitrate, o->bytes, o->qp,
           (unsigned)o->feedback_frames,
           (unsigned long long)o->earned_bits,
           (unsigned long long)o->actual_bits, o->target_bits);
  }
  /* owf=2 frontier for the flushed outputs must still be exact. */
  TASK_CHECK(outs.v[5].feedback_frames == 3);
  TASK_CHECK(outs.v[5].actual_bits ==
             (uint64_t)(outs.v[0].bytes + outs.v[1].bytes + outs.v[2].bytes) * 8ULL);

  out_list_free(&outs);
  return 0;
}

static int run_mode_off_comparison(const kvz_api *api, int bitrate, int qp,
                                   const char *label)
{
  enum { N = 24 };
  int32_t weird[N];
  for (int n = 0; n < N; ++n) {
    weird[n] = (n & 1) ? -((n + 1) * 137) : (1000000 + n);
  }

  kvz_config *c1 = make_config(api, 0, 0, 2, bitrate, qp, 0);
  TASK_CHECK(c1 != NULL);
  kvz_encoder *e1 = api->encoder_open(c1);
  TASK_CHECK(e1 != NULL);
  api->config_destroy(c1);
  fb_out_list_t zero = { 0 };
  TASK_CHECK(collect_sequence(api, e1, N, NULL, -1, 16, &zero) == 0);
  api->encoder_close(e1);

  kvz_config *c2 = make_config(api, 0, 0, 2, bitrate, qp, 0);
  TASK_CHECK(c2 != NULL);
  kvz_encoder *e2 = api->encoder_open(c2);
  TASK_CHECK(e2 != NULL);
  api->config_destroy(c2);
  fb_out_list_t garbage = { 0 };
  TASK_CHECK(collect_sequence(api, e2, N, weird, -1, 16, &garbage) == 0);
  api->encoder_close(e2);

  TASK_CHECK(zero.n == (size_t)N && garbage.n == (size_t)N);
  for (int k = 0; k < N; ++k) {
    TASK_CHECK(zero.v[k].bytes == garbage.v[k].bytes);
    TASK_CHECK(zero.v[k].stream_hash == garbage.v[k].stream_hash);
    TASK_CHECK(zero.v[k].recon_hash == garbage.v[k].recon_hash);
    /* Mode off: the new diagnostics stay zero and the field is ignored
     * even when it carries positive or negative garbage. */
    TASK_CHECK(garbage.v[k].rc_bitrate == 0);
    TASK_CHECK(garbage.v[k].feedback_frames == 0);
    TASK_CHECK(garbage.v[k].earned_bits == 0);
    TASK_CHECK(garbage.v[k].actual_bits == 0);
    TASK_CHECK(garbage.v[k].target_bits == 0.0);
  }
  uint64_t total = 0;
  for (int k = 0; k < N; ++k) total += zero.v[k].bytes;
  printf("  [compat] mode-off %s: %d frames byte-identical with rc_bitrate "
         "ignored, total_bytes=%llu\n", label, N,
         (unsigned long long)total);

  out_list_free(&zero);
  out_list_free(&garbage);
  return 0;
}

static int case_compat_mode_off_bytes(void)
{
  const kvz_api *api = fb_api();
  /* Fixed QP (no rate control), like the task baseline encode(0,0,0). */
  TASK_CHECK(run_mode_off_comparison(api, 0, 28, "fixed-QP qp=28") == 0);
  /* Fixed lambda bitrate, like the task baseline encode(100000,0,0). */
  TASK_CHECK(run_mode_off_comparison(api, 100000, 28, "fixed-bitrate 100kbps") == 0);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Task case registration (consumed by task_support/driver.c)          */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
  { "credit", "fractional_target_30000_1001",        case_credit_fractional_targets },
  { "credit", "rational_prefix_long_remainder",      case_credit_rational_prefix_remainder },
  { "credit", "switch_debt_distinction_example",     case_credit_switch_debt_distinction },

  { "pipeline", "dynamic_rates_owf0_real_encode",   case_pipeline_dynamic_rates_owf0 },
  { "pipeline", "switch_effect_matched_history",     case_pipeline_switch_effect_matched_history },
  { "pipeline", "owf2_wpp_ring_reuse_frontier",     case_pipeline_owf2_wpp_ring },
  { "pipeline", "wpp_owf0_threads_real_encode",     case_pipeline_wpp_owf0 },
  { "pipeline", "same_pts_interleaved_instances",   case_pipeline_same_pts_interleaved },

  { "compat", "open_rejects_unsupported_configs",   case_compat_open_rejects_unsupported },
  { "compat", "negative_retry_and_flush",           case_compat_negative_retry_flush },
  { "compat", "mode_off_fixed_qp_bitrate_bytes",    case_compat_mode_off_bytes },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
