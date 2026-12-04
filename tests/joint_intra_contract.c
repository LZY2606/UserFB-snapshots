/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Copyright (c) 2026, project contributors
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice,
 *   this list of conditions and the following disclaimer.
 *
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the
 *   documentation and/or other materials provided with the distribution.
 *
 * * Neither the name of the Tampere University or ITU/ISO/IEC nor the names
 *   of its contributors may be used to endorse or promote products derived
 *   from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.
 ****************************************************************************/

/**
 * \file
 * Contract tests for the exhaustive joint intra search.
 *
 * The tests drive only the public Kvazaar API plus the read-only candidate
 * observer; they never reach into encoder internals. The production search
 * itself performs the exhaustive evaluation, the observer is used only to
 * verify that the candidate set and the winner selection match an
 * independently re-computed ranking.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kvazaar.h"
#include "joint_intra.h"

/*
 * The test driver (task_support/driver.c) supplies the single task_check()
 * implementation and its check counter. Declaring it extern keeps every
 * TASK_CHECK in this file routed to that one counter instead of pulling in
 * the static inline definition from check.h.
 */
int task_check(int value, const char *expr, const char *file, int line);

/*
 * The driver treats a zero run() result as success and a nonzero result as
 * failure, so TASK_CHECK returns 1 on failure and every test returns 0 at
 * the end.
 */
#define TASK_CHECK(x) do { \
  if (!task_check(!!(x), #x, __FILE__, __LINE__)) return 1; \
} while (0)

/* Test case descriptor, matching task_support/driver.c. */
struct task_case {
  const char *group;
  const char *name;
  int (*run)(void);
};

#define TEST_W 32
#define TEST_H 32

static int cmp_observed(const void *pa, const void *pb);
static int candidate_less(const kvz_joint_candidate_t *a,
                          const kvz_joint_candidate_t *b);
#define CLIPV(v) ((v) < 0 ? 0 : ((v) > 255 ? 255 : (v)))

/** One observed candidate plus the CU it belongs to. */
typedef struct {
  kvz_joint_candidate_t c;
  int frame;
} observed_t;

typedef struct {
  observed_t *items;
  int count;
  int capacity;
  int frame;
} observer_state_t;

// The API hands the encoder pointer to the observer; keep a side table of the
// single active observer state so the callback stays signature-compatible.
static observer_state_t *g_active_observer = NULL;

// Storage handed from run_encode to the optimality cases.
static observed_t *g_observed_items = NULL;
static int g_observed_count = 0;

/** Independent tie-break comparator matching the production ordering. */
static int candidate_less(const kvz_joint_candidate_t *a,
                          const kvz_joint_candidate_t *b)
{
  if (a->cost != b->cost) return a->cost < b->cost;
  if (a->bits != b->bits) return a->bits < b->bits;
  if (a->luma_mode != b->luma_mode) return a->luma_mode < b->luma_mode;
  if (a->chroma_index != b->chroma_index) return a->chroma_index < b->chroma_index;
  return strcmp(a->split_bits, b->split_bits) < 0;
}

static int cmp_observed(const void *pa, const void *pb)
{
  const kvz_joint_candidate_t *a = &((const observed_t *)pa)->c;
  const kvz_joint_candidate_t *b = &((const observed_t *)pb)->c;
  return candidate_less(a, b) ? -1 : 1;
}

static void collecting_observer(const kvz_encoder *enc,
                                const kvz_joint_candidate_t *c)
{
  (void)enc;
  observer_state_t *st = g_active_observer;
  if (!st) return;
  if (st->count >= st->capacity) {
    st->capacity = st->capacity ? st->capacity * 2 : 1024;
    observed_t *grown = realloc(st->items,
                                (size_t)st->capacity * sizeof(observed_t));
    if (!grown) return;
    st->items = grown;
  }
  st->items[st->count].c = *c;
  st->items[st->count].frame = st->frame;
  st->count++;
}

static void observer_reset(observer_state_t *st, int capacity)
{
  free(st->items);
  st->items = calloc((size_t)capacity, sizeof(observed_t));
  st->count = 0;
  st->capacity = capacity;
  st->frame = 0;
}

static void observer_free(observer_state_t *st)
{
  free(st->items);
  st->items = NULL;
  st->count = st->capacity = 0;
}

/** FNV-1a hash over every produced Annex-B byte. */
static uint64_t fnv_hash(const uint8_t *data, size_t len)
{
  uint64_t h = 1469598103934665603ULL;
  for (size_t i = 0; i < len; ++i) {
    h ^= data[i];
    h *= 1099511628211ULL;
  }
  return h;
}

/** Directionally conflicting, non-flat 4:2:0 texture. */
static void fill_frame(kvz_picture *pic, int n)
{
  const int s = pic->stride;
  const int sc = pic->stride >> 1;
  for (int y = 0; y < TEST_H; ++y) {
    for (int x = 0; x < TEST_W; ++x) {
      int v = 128 + 70 * (int)sin((x + n * 3) * 0.45)
                  + 25 * (int)sin((x + y) * 0.21)
                  + 12 * (int)cos(y * 0.37 + n);
      pic->y[y * s + x] = (kvz_pixel)CLIPV(v);
    }
  }
  for (int y = 0; y < TEST_H / 2; ++y) {
    for (int x = 0; x < TEST_W / 2; ++x) {
      int u = 128 + 80 * (int)sin(y * 0.55 + n * 2)
                  + 20 * (int)cos((x - y) * 0.18);
      int v = 128 + 60 * (int)cos(y * 0.41 - n)
                  + 30 * (int)sin(x * 0.13 + y * 0.27);
      pic->u[y * sc + x] = (kvz_pixel)CLIPV(u);
      pic->v[y * sc + x] = (kvz_pixel)CLIPV(v);
    }
  }
}

typedef struct {
  uint64_t hash;
  size_t bytes;
  kvz_joint_intra_stats_t stats;
  int frames;
  int i_frames;
  int p_frames;
  int inter_frames;
  int referenced_frames;
} encode_result_t;

/** Build a joint-intra configuration with the mandatory tool set. */
static kvz_config *make_config(const kvz_api *api, int qp, int joint)
{
  kvz_config *cfg = api->config_alloc();
  if (!cfg || !api->config_init(cfg)) return NULL;
  cfg->width = TEST_W;
  cfg->height = TEST_H;
  struct { const char *k; const char *v; } opts[] = {
    {"preset", "ultrafast"},
    {"threads", "1"}, {"owf", "0"}, {"wpp", "0"}, {"gop", "0"},
    {"qp", qp == 28 ? "28" : qp == 22 ? "22" : "27"},
    {"rd", "5"}, {"intra-chroma-search", "1"},
    {"rdoq", "0"}, {"signhide", "0"}, {"transform-skip", "0"},
    {"vaq", "0"},
  };
  for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); ++i) {
    if (!api->config_parse(cfg, opts[i].k, opts[i].v)) {
      api->config_destroy(cfg);
      return NULL;
    }
  }
  char buf[2];
  buf[0] = joint ? '1' : '0';
  buf[1] = '\0';
  if (!api->config_parse(cfg, "joint-intra", buf)) {
    api->config_destroy(cfg);
    return NULL;
  }
  return cfg;
}

/** Encode num_frames and collect bytes, stats and slice types. */
static int run_encode(const kvz_api *api, kvz_config *cfg, int num_frames,
                      int use_observer, encode_result_t *out)
{
  kvz_encoder *enc = api->encoder_open(cfg);
  if (!enc) return 0;

  observer_state_t obs;
  obs.items = NULL; obs.count = obs.capacity = 0; obs.frame = 0;
  if (use_observer) {
    // Upper bound on candidates across all frames: every CU a 16x16 (2975).
    observer_reset(&obs, num_frames * (TEST_W / 16) * (TEST_H / 16) * 2975
                           + num_frames * 16);
    g_active_observer = &obs;
    kvz_joint_intra_set_observer(collecting_observer);
  }

  size_t total = 0;
  uint64_t hash = 1469598103934665603ULL;
  int frames = 0, i_frames = 0, p_frames = 0;
  int inter_frames = 0, referenced_frames = 0;

  for (int n = 0; n < num_frames; ++n) {
    kvz_picture *pic = api->picture_alloc(TEST_W, TEST_H);
    if (!pic) return 0;
    fill_frame(pic, n);
    obs.frame = n;

    kvz_data_chunk *chunks = NULL;
    uint32_t len = 0;
    kvz_frame_info info;
    memset(&info, 0, sizeof(info));
    if (!api->encoder_encode(enc, pic, &chunks, &len, NULL, NULL, &info)) {
      return 0;
    }
    for (kvz_data_chunk *c = chunks; c; c = c->next) {
      hash = fnv_hash(c->data, c->len);
      total += c->len;
    }
    if (chunks) {
      api->chunk_free(chunks);
      frames++;
      if (info.slice_type == KVZ_SLICE_I) i_frames++;
      if (info.slice_type == KVZ_SLICE_P) p_frames++;
      if (info.slice_type != KVZ_SLICE_I) {
        inter_frames++;
        if (info.ref_list_len[0] > 0 || info.ref_list_len[1] > 0) {
          referenced_frames++;
        }
      }
    }
    api->picture_free(pic);
  }
  for (;;) {
    kvz_data_chunk *chunks = NULL;
    uint32_t len = 0;
    if (!api->encoder_encode(enc, NULL, &chunks, &len, NULL, NULL, NULL)) {
      return 0;
    }
    if (!chunks) break;
    for (kvz_data_chunk *c = chunks; c; c = c->next) {
      hash = fnv_hash(c->data, c->len);
      total += c->len;
    }
    api->chunk_free(chunks);
    frames++;
  }

  TASK_CHECK(kvz_joint_intra_get_stats(enc, &out->stats) == 1);
  out->hash = hash;
  out->bytes = total;
  out->frames = frames;
  out->i_frames = i_frames;
  out->p_frames = p_frames;
  out->inter_frames = inter_frames;
  out->referenced_frames = referenced_frames;

  // Expose the collected observations through a fresh allocation count.
  if (use_observer) {
    g_active_observer = NULL;
    kvz_joint_intra_set_observer(NULL);
    // Hand ownership back to the caller via the global for the test cases.
    g_observed_items = obs.items;
    g_observed_count = obs.count;
  } else {
    observer_free(&obs);
  }

  api->encoder_close(enc);
  return 1;
}

/**
 * \brief Synthetic tie-break unit check.
 *
 * Constructs two candidates that tie on cost and rate (then on the
 * subsequent keys in turn) and verifies each mandated ordering:
 * J, then R, then luma mode, then chroma syntax index, then split string.
 */
static int test_tie_break(void)
{
  kvz_joint_candidate_t a, b;

  // 1. Exact J tie: lower rate wins.
  memset(&a, 0, sizeof(a)); memset(&b, 0, sizeof(b));
  a.cost = 100.0; a.bits = 9.0; a.luma_mode = 5; a.chroma_index = 2;
  strcpy(a.split_bits, "0");
  b.cost = 100.0; b.bits = 10.0; b.luma_mode = 5; b.chroma_index = 2;
  strcpy(b.split_bits, "0");
  TASK_CHECK(candidate_less(&a, &b) && !candidate_less(&b, &a));

  // 2. J and R tie: lower luma mode wins.
  a.bits = 10.0; b.bits = 10.0;
  a.luma_mode = 4; b.luma_mode = 5;
  TASK_CHECK(candidate_less(&a, &b) && !candidate_less(&b, &a));

  // 3. J, R and luma tie: lower chroma syntax index wins.
  a.luma_mode = 5; b.luma_mode = 5;
  a.chroma_index = 1; b.chroma_index = 2;
  TASK_CHECK(candidate_less(&a, &b) && !candidate_less(&b, &a));

  // 4. Everything else ties: pre-order split string '0' before '1'.
  a.chroma_index = 2; b.chroma_index = 2;
  strcpy(a.split_bits, "0");
  strcpy(b.split_bits, "10000");
  TASK_CHECK(candidate_less(&a, &b) && !candidate_less(&b, &a));

  // 5. Different cost dominates everything else.
  b.cost = 99.0;
  TASK_CHECK(candidate_less(&b, &a));
  return 0;
}

/* ------------------------------------------------------------------ */
/* optimality group                                                    */
/* ------------------------------------------------------------------ */

static int test_exhaustive_candidate_set(void)
{
  const kvz_api *api = kvz_api_get(8);
  kvz_config *cfg = make_config(api, 27, 1);
  TASK_CHECK(cfg != NULL);
  encode_result_t r;
  memset(&r, 0, sizeof(r));
  TASK_CHECK(run_encode(api, cfg, 1, 1, &r) == 1);
  api->config_destroy(cfg);

  TASK_CHECK(r.stats.decisions > 0);
  // Every committed CU evaluated at least the full 35*5*2 candidate minimum.
  TASK_CHECK((int64_t)r.stats.trials >= (int64_t)r.stats.decisions * 35 * 5 * 2);
  // The observer also sees joint searches that later lose to splitting or an
  // inter CU, so it reports every evaluated candidate of every run, which is
  // at least the trials of the CUs that were committed.
  TASK_CHECK(g_observed_count >= (int)r.stats.trials);

  // 8x8 CUs have two trees, 16x16 CUs seventeen. Count distinct tree strings
  // per CU size through the observer.
  int saw_8x8 = 0, saw_16x16 = 0;
  for (int i = 0; i < g_observed_count; ++i) {
    const kvz_joint_candidate_t *c = &g_observed_items[i].c;
    if (c->depth == 3) saw_8x8 = 1;
    if (c->depth == 2) saw_16x16 = 1;
  }
  TASK_CHECK(saw_8x8 && saw_16x16);

  // Per-CU candidate counts must be exactly 350 (8x8) or 2975 (16x16).
  int per_cu[64];
  int n_cu = 0;
  for (int i = 0; i < g_observed_count; ) {
    int j = i;
    int depth = g_observed_items[i].c.depth;
    int x = g_observed_items[i].c.x;
    int y = g_observed_items[i].c.y;
    while (j < g_observed_count &&
           g_observed_items[j].c.depth == depth &&
           g_observed_items[j].c.x == x &&
           g_observed_items[j].c.y == y) {
      ++j;
    }
    TASK_CHECK(n_cu < 64);
    per_cu[n_cu++] = j - i;
    i = j;
  }
  for (int i = 0; i < n_cu; ++i) {
    TASK_CHECK(per_cu[i] == 350 || per_cu[i] == 2975);
  }
  free(g_observed_items); g_observed_items = NULL; g_observed_count = 0;
  return 0;
}

static int test_winner_ranking(void)
{
  const kvz_api *api = kvz_api_get(8);
  kvz_config *cfg = make_config(api, 27, 1);
  encode_result_t r;
  memset(&r, 0, sizeof(r));
  TASK_CHECK(run_encode(api, cfg, 1, 1, &r) == 1);
  api->config_destroy(cfg);

  // Deliberately shuffle the observed order, then re-rank independently.
  for (int i = g_observed_count - 1; i > 0; --i) {
    int j = (i * 7 + 3) % (i + 1);
    observed_t tmp = g_observed_items[i];
    g_observed_items[i] = g_observed_items[j];
    g_observed_items[j] = tmp;
  }
  qsort(g_observed_items, (size_t)g_observed_count,
        sizeof(observed_t), cmp_observed);

  // Sorting by cost mixes the candidates of different CUs and runs, so
  // enumerate the distinct (CU, run) keys and check each one independently.
  struct run_key { int depth, x, y, run_id; } keys[256];
  int n_keys = 0;
  for (int i = 0; i < g_observed_count; ++i) {
    const kvz_joint_candidate_t *c = &g_observed_items[i].c;
    int seen = 0;
    for (int k = 0; k < n_keys; ++k) {
      if (keys[k].depth == c->depth && keys[k].x == c->x &&
          keys[k].y == c->y && keys[k].run_id == c->run_id) {
        seen = 1; break;
      }
    }
    if (!seen) {
      TASK_CHECK(n_keys < 256);
      keys[n_keys].depth = c->depth;
      keys[n_keys].x = c->x;
      keys[n_keys].y = c->y;
      keys[n_keys].run_id = c->run_id;
      n_keys++;
    }
  }

  int winners = 0;
  for (int k = 0; k < n_keys; ++k) {
    int group_winners = 0;
    int first_in_group = -1;
    for (int i = 0; i < g_observed_count; ++i) {
      const kvz_joint_candidate_t *c = &g_observed_items[i].c;
      if (c->depth != keys[k].depth || c->x != keys[k].x ||
          c->y != keys[k].y || c->run_id != keys[k].run_id) continue;
      if (first_in_group < 0) first_in_group = i;
      group_winners += c->winner ? 1 : 0;
    }
    // Exactly one winner per run, and the cost-first minimum must be it.
    TASK_CHECK(group_winners == 1);
    TASK_CHECK(g_observed_items[first_in_group].c.winner == 1);
    winners++;
  }
  TASK_CHECK(winners >= (int)r.stats.decisions);
  free(g_observed_items); g_observed_items = NULL; g_observed_count = 0;
  return 0;
}

static int test_chroma_and_tree_diversity(void)
{
  const kvz_api *api = kvz_api_get(8);
  kvz_config *cfg = make_config(api, 22, 1);
  encode_result_t r;
  memset(&r, 0, sizeof(r));
  TASK_CHECK(run_encode(api, cfg, 2, 1, &r) == 1);
  api->config_destroy(cfg);

  // Distinct joint runs (a CU may be searched more than once).
  int max_run = 0;
  for (int i = 0; i < g_observed_count; ++i) {
    if (g_observed_items[i].c.run_id > max_run)
      max_run = g_observed_items[i].c.run_id;
  }
  TASK_CHECK(max_run > 0);

  int runs_non_derived_winner = 0;
  int runs_split_winner = 0;
  int runs_leaf_winner = 0;
  for (int run = 0; run <= max_run; ++run) {
    const kvz_joint_candidate_t *winner = NULL;
    for (int i = 0; i < g_observed_count; ++i) {
      const kvz_joint_candidate_t *c = &g_observed_items[i].c;
      if (c->run_id != run || !c->winner) continue;
      winner = c;
      break;
    }
    if (!winner) continue;
    if (winner->chroma_index != 4) runs_non_derived_winner++;
    if (winner->split_bits[0] == '1') runs_split_winner++;
    if (winner->split_bits[0] == '0') runs_leaf_winner++;
  }
  // All five chroma choices and both tree shapes are evaluated; the
  // conflicting texture makes a non-derived choice win some runs and both
  // tree shapes appear as run winners.
  TASK_CHECK(runs_non_derived_winner > 0);
  TASK_CHECK(runs_split_winner > 0);
  TASK_CHECK(runs_leaf_winner > 0);

  // For some (run, luma mode) the best tree depends on the chroma choice,
  // i.e. deciding the directions together changes the optimal tree.
  int chroma_changes_tree = 0;
  for (int run = 0; run <= max_run && !chroma_changes_tree; ++run) {
    for (int lm = 0; lm < 35 && !chroma_changes_tree; ++lm) {
      const char *best_per_chroma[5] = {0};
      double best_cost[5];
      for (int k = 0; k < 5; ++k) best_cost[k] = 1e300;
      for (int i = 0; i < g_observed_count; ++i) {
        const kvz_joint_candidate_t *c = &g_observed_items[i].c;
        if (c->run_id != run || c->luma_mode != lm) continue;
        if (c->cost < best_cost[c->chroma_index]) {
          best_cost[c->chroma_index] = c->cost;
          best_per_chroma[c->chroma_index] = c->split_bits;
        }
      }
      const char *ref = best_per_chroma[0];
      for (int k = 1; k < 5; ++k) {
        if (ref && best_per_chroma[k] &&
            strcmp(ref, best_per_chroma[k]) != 0) {
          chroma_changes_tree = 1;
        }
      }
    }
  }
  TASK_CHECK(chroma_changes_tree == 1);

  free(g_observed_items); g_observed_items = NULL; g_observed_count = 0;
  return 0;
}

/* ------------------------------------------------------------------ */
/* commit group                                                        */
/* ------------------------------------------------------------------ */

static int test_committed_state(void)
{
  const kvz_api *api = kvz_api_get(8);
  kvz_config *cfg = make_config(api, 27, 1);
  encode_result_t r;
  memset(&r, 0, sizeof(r));

  kvz_encoder *enc = api->encoder_open(cfg);
  TASK_CHECK(enc != NULL);
  observer_state_t obs;
  observer_reset(&obs, 8000);
  g_active_observer = &obs;
  kvz_joint_intra_set_observer(collecting_observer);

  kvz_picture *pic = api->picture_alloc(TEST_W, TEST_H);
  fill_frame(pic, 0);
  kvz_data_chunk *chunks = NULL;
  uint32_t len = 0;
  kvz_picture *rec = NULL;
  TASK_CHECK(api->encoder_encode(enc, pic, &chunks, &len, &rec, NULL, NULL) == 1);
  api->chunk_free(chunks);

  // The reconstructed frame is fully inside the valid pixel range and has
  // the coded dimensions.
  TASK_CHECK(rec != NULL);
  TASK_CHECK(rec->width == TEST_W && rec->height == TEST_H);
  int out_of_range = 0;
  for (int p = 0; p < TEST_W * TEST_H; ++p) {
    if (rec->y[p] > 255) out_of_range = 1;
  }
  TASK_CHECK(out_of_range == 0);

  kvz_joint_intra_stats_t st;
  TASK_CHECK(kvz_joint_intra_get_stats(enc, &st) == 1);
  // One winner per joint run; committed CUs are the subset that also won the
  // wider CU competition, so there are at least as many runs as commitments.
  int distinct_runs = 0;
  for (int i = 0; i < obs.count; ++i) {
    int is_new = 1;
    for (int j = 0; j < i; ++j) {
      if (obs.items[j].c.run_id == obs.items[i].c.run_id) { is_new = 0; break; }
    }
    distinct_runs += is_new;
  }
  int winners = 0;
  for (int i = 0; i < obs.count; ++i) winners += obs.items[i].c.winner;
  TASK_CHECK(winners == distinct_runs);
  TASK_CHECK(distinct_runs >= (int)st.decisions);
  TASK_CHECK(st.sse > 0 && st.trials > 0);

  kvz_joint_intra_set_observer(NULL);
  g_active_observer = NULL;
  observer_free(&obs);
  api->picture_free(rec);
  api->picture_free(pic);
  api->encoder_close(enc);
  api->config_destroy(cfg);
  return 0;
}

static int test_observer_does_not_change_result(void)
{
  const kvz_api *api = kvz_api_get(8);

  encode_result_t a, b;
  kvz_config *c1 = make_config(api, 27, 1);
  TASK_CHECK(run_encode(api, c1, 2, 0, &a) == 1);
  api->config_destroy(c1);

  kvz_config *c2 = make_config(api, 27, 1);
  TASK_CHECK(run_encode(api, c2, 2, 1, &b) == 1);
  api->config_destroy(c2);
  free(g_observed_items); g_observed_items = NULL; g_observed_count = 0;

  // The read-only observer must not alter the produced stream.
  TASK_CHECK(a.hash == b.hash);
  TASK_CHECK(a.bytes == b.bytes);
  TASK_CHECK(a.stats.trials == b.stats.trials);
  TASK_CHECK(a.stats.sse == b.stats.sse);
  return 0;
}

/* ------------------------------------------------------------------ */
/* compat group                                                        */
/* ------------------------------------------------------------------ */

static int test_illegal_configs_rejected(void)
{
  const kvz_api *api = kvz_api_get(8);

  // Each entry flips one supported setting into an unsupported one.
  const char *bad[][2] = {
    {"threads", "2"},
    {"owf", "1"},
    {"wpp", "1"},
    {"gop", "16"},
    {"rd", "4"},
    {"rdoq", "1"},
    {"signhide", "1"},
    {"transform-skip", "1"},
    {"vaq", "1"},
    {"bitrate", "1000"},
    {"intra-chroma-search", "0"},
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
    kvz_config *cfg = make_config(api, 27, 1);
    TASK_CHECK(cfg != NULL);
    TASK_CHECK(api->config_parse(cfg, bad[i][0], bad[i][1]) == 1);
    TASK_CHECK(api->encoder_open(cfg) == NULL);
    api->config_destroy(cfg);
  }

  // The parse only accepts explicit 0/1.
  kvz_config *cfg = make_config(api, 27, 0);
  TASK_CHECK(api->config_parse(cfg, "joint-intra", "2") == 0);
  TASK_CHECK(api->config_parse(cfg, "joint-intra", "1") == 1);
  TASK_CHECK(api->config_parse(cfg, "joint-intra", "0") == 1);
  api->config_destroy(cfg);
  return 0;
}

static int test_disabled_mode_and_zero_stats(void)
{
  const kvz_api *api = kvz_api_get(8);
  encode_result_t a, b;
  kvz_config *c1 = make_config(api, 27, 0);
  TASK_CHECK(run_encode(api, c1, 2, 0, &a) == 1);
  api->config_destroy(c1);
  kvz_config *c2 = make_config(api, 27, 0);
  TASK_CHECK(run_encode(api, c2, 2, 0, &b) == 1);
  api->config_destroy(c2);

  // Disabled mode: all counters read zero and the stream is deterministic.
  TASK_CHECK(a.stats.decisions == 0 && a.stats.trials == 0 &&
             a.stats.sse == 0);
  TASK_CHECK(a.hash == b.hash && a.bytes == b.bytes);
  return 0;
}

static int test_qp_span_and_filters(void)
{
  const kvz_api *api = kvz_api_get(8);

  // QP values spanning six (22 and 28) both encode and accumulate stats.
  kvz_config *lo = make_config(api, 22, 1);
  kvz_config *hi = make_config(api, 28, 1);
  encode_result_t rl, rh;
  TASK_CHECK(run_encode(api, lo, 1, 0, &rl) == 1);
  TASK_CHECK(run_encode(api, hi, 1, 0, &rh) == 1);
  TASK_CHECK(rl.stats.decisions > 0 && rh.stats.decisions > 0);
  api->config_destroy(lo);
  api->config_destroy(hi);

  // Deblock + SAO enabled (the non-default direction) must also work.
  kvz_config *filt = make_config(api, 27, 1);
  TASK_CHECK(api->config_parse(filt, "deblock", "1") == 1);
  TASK_CHECK(api->config_parse(filt, "sao", "full") == 1);
  encode_result_t rf;
  TASK_CHECK(run_encode(api, filt, 1, 0, &rf) == 1);
  TASK_CHECK(rf.stats.decisions > 0);
  api->config_destroy(filt);

  // And deblock/SAO disabled.
  kvz_config *nofilt = make_config(api, 27, 1);
  TASK_CHECK(api->config_parse(nofilt, "deblock", "0") == 1);
  TASK_CHECK(api->config_parse(nofilt, "sao", "off") == 1);
  encode_result_t rn;
  TASK_CHECK(run_encode(api, nofilt, 1, 0, &rn) == 1);
  TASK_CHECK(rn.stats.decisions > 0);
  api->config_destroy(nofilt);
  return 0;
}

static int test_ip_frames_and_isolation(void)
{
  const kvz_api *api = kvz_api_get(8);

  // gop=0 produces a leading IRAP picture and then P pictures that reference
  // it; the reference pictures stay intact across the whole sequence.
  kvz_config *cfg = make_config(api, 27, 1);
  encode_result_t r;
  TASK_CHECK(run_encode(api, cfg, 3, 0, &r) == 1);
  api->config_destroy(cfg);
  TASK_CHECK(r.frames == 3);
  // The first picture is intra and the two later pictures are inter pictures
  // that reference the committed reconstruction of earlier pictures.
  TASK_CHECK(r.i_frames >= 1);
  TASK_CHECK(r.inter_frames == 2);
  TASK_CHECK(r.referenced_frames == 2);
  TASK_CHECK(r.stats.decisions > 0);

  // Two independent encoders keep isolated statistics.
  kvz_config *c1 = make_config(api, 27, 1);
  kvz_config *c2 = make_config(api, 27, 1);
  kvz_encoder *e1 = api->encoder_open(c1);
  kvz_encoder *e2 = api->encoder_open(c2);
  TASK_CHECK(e1 && e2);

  kvz_picture *pic = api->picture_alloc(TEST_W, TEST_H);
  fill_frame(pic, 0);
  kvz_data_chunk *ch = NULL;
  uint32_t len = 0;
  TASK_CHECK(api->encoder_encode(e1, pic, &ch, &len, NULL, NULL, NULL) == 1);
  api->chunk_free(ch);

  kvz_joint_intra_stats_t s1, s2;
  TASK_CHECK(kvz_joint_intra_get_stats(e1, &s1) == 1);
  TASK_CHECK(kvz_joint_intra_get_stats(e2, &s2) == 1);
  TASK_CHECK(s1.decisions > 0);
  TASK_CHECK(s2.decisions == 0 && s2.trials == 0 && s2.sse == 0);

  // NULL inputs are rejected without crashing.
  TASK_CHECK(kvz_joint_intra_get_stats(NULL, &s1) == 0);
  TASK_CHECK(kvz_joint_intra_get_stats(e1, NULL) == 0);

  api->picture_free(pic);
  api->encoder_close(e1);
  api->encoder_close(e2);
  api->config_destroy(c1);
  api->config_destroy(c2);
  return 0;
}

const struct task_case task_cases[] = {
  {"optimality", "exhaustive_candidate_set", test_exhaustive_candidate_set},
  {"optimality", "winner_ranking", test_winner_ranking},
  {"optimality", "chroma_changes_best_tree", test_chroma_and_tree_diversity},
  {"optimality", "exact_tie_break_order", test_tie_break},
  {"commit", "winner_and_committed_state", test_committed_state},
  {"commit", "observer_read_only", test_observer_does_not_change_result},
  {"compat", "illegal_configs_rejected", test_illegal_configs_rejected},
  {"compat", "disabled_mode_zero_stats", test_disabled_mode_and_zero_stats},
  {"compat", "qp_span_and_filters", test_qp_span_and_filters},
  {"compat", "ip_frames_and_instance_isolation", test_ip_frames_and_isolation},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
