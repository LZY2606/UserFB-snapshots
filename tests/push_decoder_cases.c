/* Push decoder test cases.  Registered through task_cases/task_case_count
   and driven by task_support/driver.c (no main here). */

#include "task_support/check.h"
#include "dec/push_decoder.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "test_streams.h"

#define TS_WIDTH 64
#define TS_HEIGHT 64
#define TS33_FRAMES 33
#define TS33_HASH 0xb0d6b0bb2e6be80cULL
#define TS6_FRAMES 6
#define TS6_HASH 0xb7240b86a79003d6ULL

typedef struct {
  uint64_t hash;
  unsigned frames;
  unsigned bad;
} sink_t;

static void sink_reset(sink_t *s)
{
  s->hash = 14695981039346656037ULL;
  s->frames = 0;
  s->bad = 0;
}

static void sink_take(sink_t *s, const thor_frame *f)
{
  unsigned p;
  if (f->width != TS_WIDTH || f->height != TS_HEIGHT)
    s->bad++;
  if (f->display_number != s->frames)
    s->bad++;
  for (p = 0; p < 3; p++) {
    unsigned w = p ? TS_WIDTH / 2 : TS_WIDTH;
    unsigned h = p ? TS_HEIGHT / 2 : TS_HEIGHT;
    unsigned y;
    if (!f->planes[p] || f->strides[p] < w) {
      s->bad++;
      continue;
    }
    for (y = 0; y < h; y++) {
      const unsigned char *row = f->planes[p] + (size_t)y * f->strides[p];
      unsigned x;
      for (x = 0; x < w; x++) {
        s->hash ^= row[x];
        s->hash *= 1099511628211ULL;
      }
    }
  }
  s->frames++;
}

static int drain_all(thor_decoder *d, sink_t *snk)
{
  thor_frame f;
  int s;
  while ((s = thor_decoder_next(d, &f)) == 1)
    sink_take(snk, &f);
  return s < 0 ? -1 : 0;
}

/* Feed n bytes, draining frames and resolving display backpressure */
static int push_bytes(thor_decoder *d, const unsigned char *p, size_t n, sink_t *snk)
{
  size_t pos = 0;
  while (pos < n) {
    size_t used = 0;
    int s = thor_decoder_feed(d, p + pos, n - pos, &used);
    if (s < 0 || used > n - pos)
      return -1;
    pos += used;
    if (drain_all(d, snk))
      return -1;
    while (s == 1) {
      s = thor_decoder_feed(d, NULL, 0, &used);
      if (s < 0)
        return -1;
      if (drain_all(d, snk))
        return -1;
    }
  }
  return 0;
}

static int finish_and_drain(thor_decoder *d, sink_t *snk)
{
  for (;;) {
    size_t used = 0;
    int fs = thor_decoder_finish(d);
    if (fs < 0)
      return -1;
    if (drain_all(d, snk))
      return -1;
    if (fs == 0)
      return 0;
    if (thor_decoder_feed(d, NULL, 0, &used) < 0)
      return -1;
    if (drain_all(d, snk))
      return -1;
  }
}

/* Decode a complete stream in chunks of the given size */
static int decode_all(const unsigned char *bit, size_t n, size_t chunk, sink_t *snk)
{
  thor_decoder *d = thor_decoder_create();
  size_t pos;
  int ret = -1;
  if (!d)
    return -1;
  sink_reset(snk);
  for (pos = 0; pos < n; pos += chunk) {
    size_t c = n - pos < chunk ? n - pos : chunk;
    if (push_bytes(d, bit + pos, c, snk))
      goto done;
  }
  if (finish_and_drain(d, snk))
    goto done;
  ret = 0;
done:
  thor_decoder_destroy(d);
  return ret;
}

/* ------------------------------------------------------------------ */
/* chunks group                                                        */
/* ------------------------------------------------------------------ */

static int case_chunks_whole_buffer(void)
{
  sink_t s;
  TASK_CHECK(decode_all(ts33_bit, sizeof(ts33_bit), sizeof(ts33_bit), &s) == 0);
  TASK_CHECK(s.frames == TS33_FRAMES);
  TASK_CHECK(s.bad == 0);
  TASK_CHECK(s.hash == TS33_HASH);
  return 0;
}

static int case_chunks_byte_by_byte(void)
{
  sink_t s;
  TASK_CHECK(decode_all(ts33_bit, sizeof(ts33_bit), 1, &s) == 0);
  TASK_CHECK(s.frames == TS33_FRAMES);
  TASK_CHECK(s.bad == 0);
  TASK_CHECK(s.hash == TS33_HASH);
  return 0;
}

static int case_chunks_odd_sizes(void)
{
  sink_t a, b;
  TASK_CHECK(decode_all(ts33_bit, sizeof(ts33_bit), 3, &a) == 0);
  TASK_CHECK(decode_all(ts33_bit, sizeof(ts33_bit), 999, &b) == 0);
  TASK_CHECK(a.frames == TS33_FRAMES && b.frames == TS33_FRAMES);
  TASK_CHECK(a.bad == 0 && b.bad == 0);
  TASK_CHECK(a.hash == TS33_HASH && b.hash == TS33_HASH);
  return 0;
}

static int case_chunks_all_two_segment_splits(void)
{
  size_t n = sizeof(ts6_bit);
  size_t k;
  for (k = 0; k <= n; k++) {
    thor_decoder *d = thor_decoder_create();
    sink_t s;
    TASK_CHECK(d != NULL);
    sink_reset(&s);
    TASK_CHECK(push_bytes(d, ts6_bit, k, &s) == 0);
    TASK_CHECK(push_bytes(d, ts6_bit + k, n - k, &s) == 0);
    TASK_CHECK(finish_and_drain(d, &s) == 0);
    TASK_CHECK(s.frames == TS6_FRAMES);
    TASK_CHECK(s.bad == 0);
    TASK_CHECK(s.hash == TS6_HASH);
    thor_decoder_destroy(d);
  }
  return 0;
}

static int case_chunks_sampled_splits_33(void)
{
  size_t n = sizeof(ts33_bit);
  size_t k;
  for (k = 0; k <= n; k += 977) {
    thor_decoder *d = thor_decoder_create();
    sink_t s;
    TASK_CHECK(d != NULL);
    sink_reset(&s);
    TASK_CHECK(push_bytes(d, ts33_bit, k, &s) == 0);
    TASK_CHECK(push_bytes(d, ts33_bit + k, n - k, &s) == 0);
    TASK_CHECK(finish_and_drain(d, &s) == 0);
    TASK_CHECK(s.frames == TS33_FRAMES);
    TASK_CHECK(s.bad == 0);
    TASK_CHECK(s.hash == TS33_HASH);
    thor_decoder_destroy(d);
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* backpressure group                                                  */
/* ------------------------------------------------------------------ */

/* Lazy consumer: take at most one frame per step so the reorder buffer
   fills up and the decoder reports display backpressure. */
static int case_backpressure_long_stall(void)
{
  thor_decoder *d = thor_decoder_create();
  sink_t snk;
  size_t pos = 0, n = sizeof(ts33_bit);
  int saw_bp = 0, finished = 0, done = 0;
  unsigned long iter = 0;
  TASK_CHECK(d != NULL);
  sink_reset(&snk);
  while (!done) {
    TASK_CHECK(++iter < 1000000);
    if (pos < n) {
      size_t used = 0;
      int s = thor_decoder_feed(d, ts33_bit + pos, n - pos, &used);
      TASK_CHECK(s >= 0 && used <= n - pos);
      pos += used;
      if (s == 1)
        saw_bp = 1;
    }
    else if (!finished) {
      int fs = thor_decoder_finish(d);
      TASK_CHECK(fs >= 0);
      if (fs == 0)
        finished = 1;
    }
    {
      thor_frame f;
      int t = thor_decoder_next(d, &f);
      TASK_CHECK(t >= 0);
      if (t == 1) {
        sink_take(&snk, &f);
      }
      else {
        size_t used = 0;
        int s2 = thor_decoder_feed(d, NULL, 0, &used);
        TASK_CHECK(s2 >= 0);
        if (finished) {
          thor_frame f2;
          TASK_CHECK(thor_decoder_next(d, &f2) == 0);
          done = 1;
        }
      }
    }
  }
  TASK_CHECK(saw_bp == 1);
  TASK_CHECK(snk.frames == TS33_FRAMES);
  TASK_CHECK(snk.bad == 0);
  TASK_CHECK(snk.hash == TS33_HASH);
  thor_decoder_destroy(d);
  return 0;
}

/* No frames are taken at all until the decoder stalls; finish must then
   report the blocked pending packet, and taking frames must resume it. */
static int case_backpressure_finish_with_pending(void)
{
  thor_decoder *d = thor_decoder_create();
  sink_t snk;
  size_t used = 0, pos, n = sizeof(ts33_bit);
  int s, fs, saw_fin_bp = 0, done = 0, finished = 0;
  unsigned long iter = 0;
  TASK_CHECK(d != NULL);
  sink_reset(&snk);

  s = thor_decoder_feed(d, ts33_bit, n, &used);
  TASK_CHECK(s == 1);        /* 33 frames, 32 reorder slots: must stall */
  TASK_CHECK(used < n);      /* the blocked packet's tail is not consumed */
  fs = thor_decoder_finish(d);
  TASK_CHECK(fs == 1);       /* pending packet blocked by backpressure */
  if (fs == 1)
    saw_fin_bp = 1;

  pos = used;
  while (!done) {
    thor_frame f;
    int t;
    TASK_CHECK(++iter < 1000000);
    t = thor_decoder_next(d, &f);
    TASK_CHECK(t >= 0);
    if (t == 1) {
      sink_take(&snk, &f);
      /* Taking a frame must allow the pending packet to be decoded */
      TASK_CHECK(thor_decoder_feed(d, NULL, 0, &used) >= 0);
    }
    else if (pos < n) {
      s = thor_decoder_feed(d, ts33_bit + pos, n - pos, &used);
      TASK_CHECK(s >= 0);
      pos += used;
    }
    else if (!finished) {
      fs = thor_decoder_finish(d);
      TASK_CHECK(fs >= 0);
      if (fs == 0)
        finished = 1;
      else if (fs == 1)
        saw_fin_bp = 1;
    }
    else {
      done = 1;
    }
  }
  TASK_CHECK(saw_fin_bp == 1);
  TASK_CHECK(snk.frames == TS33_FRAMES);
  TASK_CHECK(snk.bad == 0);
  TASK_CHECK(snk.hash == TS33_HASH);
  thor_decoder_destroy(d);
  return 0;
}

/* Decoded displayable frames must be fetchable before finish is called */
static int case_backpressure_frames_before_finish(void)
{
  thor_decoder *d = thor_decoder_create();
  sink_t snk;
  size_t n = sizeof(ts6_bit);
  size_t first = ((size_t)ts6_bit[0] << 24) | ((size_t)ts6_bit[1] << 16) |
                 ((size_t)ts6_bit[2] << 8) | (size_t)ts6_bit[3];
  size_t used = 0;
  thor_frame f;
  int s;
  TASK_CHECK(d != NULL);
  sink_reset(&snk);
  TASK_CHECK(first + 4 < n);
  /* Feed exactly the first packet (sequence header plus first frame) */
  s = thor_decoder_feed(d, ts6_bit, first + 4, &used);
  TASK_CHECK(s == 0 && used == first + 4);
  /* The first frame is an intra frame and displayable right away */
  TASK_CHECK(thor_decoder_next(d, &f) == 1);
  sink_take(&snk, &f);
  TASK_CHECK(snk.frames == 1);
  TASK_CHECK(push_bytes(d, ts6_bit + first + 4, n - first - 4, &snk) == 0);
  TASK_CHECK(finish_and_drain(d, &snk) == 0);
  TASK_CHECK(snk.frames == TS6_FRAMES);
  TASK_CHECK(snk.bad == 0);
  TASK_CHECK(snk.hash == TS6_HASH);
  thor_decoder_destroy(d);
  return 0;
}

/* ------------------------------------------------------------------ */
/* lifecycle group                                                     */
/* ------------------------------------------------------------------ */

static int case_lifecycle_truncated_end(void)
{
  size_t n = sizeof(ts6_bit);
  size_t first = ((size_t)ts6_bit[0] << 24) | ((size_t)ts6_bit[1] << 16) |
                 ((size_t)ts6_bit[2] << 8) | (size_t)ts6_bit[3];
  /* Half a length prefix, half of the second prefix, one byte into the
     second payload, and a truncated final payload */
  size_t cuts[5];
  unsigned i;
  cuts[0] = 2;
  cuts[1] = first + 4 + 2;
  cuts[2] = first + 4 + 1;
  cuts[3] = n - 1;
  cuts[4] = 0; /* no input at all: never a complete first packet */
  TASK_CHECK(first + 4 < n);
  for (i = 0; i < sizeof(cuts) / sizeof(cuts[0]); i++) {
    thor_decoder *d = thor_decoder_create();
    sink_t snk;
    thor_frame f;
    size_t used = 0;
    TASK_CHECK(d != NULL);
    sink_reset(&snk);
    TASK_CHECK(push_bytes(d, ts6_bit, cuts[i], &snk) == 0);
    TASK_CHECK(thor_decoder_finish(d) < 0);
    /* Terminal error state: everything stays negative, destroy still works */
    TASK_CHECK(thor_decoder_feed(d, ts6_bit, 1, &used) < 0);
    TASK_CHECK(thor_decoder_next(d, &f) < 0);
    TASK_CHECK(thor_decoder_finish(d) < 0);
    thor_decoder_destroy(d);
  }
  return 0;
}

static int case_lifecycle_post_finish(void)
{
  thor_decoder *d = thor_decoder_create();
  sink_t snk;
  size_t used = 0, n = sizeof(ts6_bit);
  thor_frame f;
  int s, t;
  unsigned got = 0;
  TASK_CHECK(d != NULL);
  sink_reset(&snk);
  /* Six frames fit into the reorder buffer: no backpressure, no draining */
  s = thor_decoder_feed(d, ts6_bit, n, &used);
  TASK_CHECK(s == 0 && used == n);
  TASK_CHECK(thor_decoder_finish(d) == 0);
  TASK_CHECK(thor_decoder_finish(d) == 0); /* repeated finish */
  /* The remaining reorder frames are delivered in order, exactly once */
  while ((t = thor_decoder_next(d, &f)) == 1) {
    sink_take(&snk, &f);
    got++;
  }
  TASK_CHECK(t == 0);
  TASK_CHECK(got == TS6_FRAMES);
  TASK_CHECK(snk.bad == 0);
  TASK_CHECK(snk.hash == TS6_HASH);
  TASK_CHECK(thor_decoder_next(d, &f) == 0);
  /* Non-empty feed after finish is rejected, empty feed is harmless */
  TASK_CHECK(thor_decoder_feed(d, ts6_bit, 1, &used) < 0);
  TASK_CHECK(thor_decoder_feed(d, NULL, 0, &used) == 0);
  TASK_CHECK(thor_decoder_finish(d) == 0);
  thor_decoder_destroy(d);
  return 0;
}

static int case_lifecycle_bad_length_prefix(void)
{
  static const unsigned char zero_len[4] = {0x00, 0x00, 0x00, 0x00};
  static const unsigned char too_big[4] = {0x00, 0x3D, 0x09, 0x01}; /* MAX_BUFFER_SIZE+1 */
  static const unsigned char huge[4] = {0xFF, 0xFF, 0xFF, 0xFF};
  const unsigned char *bad[3] = {zero_len, too_big, huge};
  unsigned i;
  for (i = 0; i < 3; i++) {
    thor_decoder *d = thor_decoder_create();
    thor_frame f;
    size_t used = 0;
    TASK_CHECK(d != NULL);
    TASK_CHECK(thor_decoder_feed(d, bad[i], 4, &used) < 0);
    /* Error state sticks */
    TASK_CHECK(thor_decoder_feed(d, bad[i], 4, &used) < 0);
    TASK_CHECK(thor_decoder_next(d, &f) < 0);
    TASK_CHECK(thor_decoder_finish(d) < 0);
    thor_decoder_destroy(d);
  }
  return 0;
}

static int case_lifecycle_fresh_and_null(void)
{
  thor_decoder *d = thor_decoder_create();
  thor_frame f;
  size_t used = 0;
  TASK_CHECK(d != NULL);
  /* Fresh instance: nothing to show, finish without a first packet fails */
  TASK_CHECK(thor_decoder_next(d, &f) == 0);
  TASK_CHECK(thor_decoder_finish(d) < 0);
  TASK_CHECK(thor_decoder_next(d, &f) < 0);
  thor_decoder_destroy(d);

  /* NULL data is only allowed with length 0 */
  d = thor_decoder_create();
  TASK_CHECK(d != NULL);
  TASK_CHECK(thor_decoder_feed(d, NULL, 5, &used) < 0);
  TASK_CHECK(thor_decoder_finish(d) < 0);
  thor_decoder_destroy(d);

  /* Empty feed on a fresh instance is a no-op */
  d = thor_decoder_create();
  TASK_CHECK(d != NULL);
  TASK_CHECK(thor_decoder_feed(d, NULL, 0, &used) == 0);
  TASK_CHECK(used == 0);
  TASK_CHECK(thor_decoder_next(d, &f) == 0);
  thor_decoder_destroy(d);
  return 0;
}

static int case_lifecycle_interleaved_instances(void)
{
  thor_decoder *a = thor_decoder_create();
  thor_decoder *b = thor_decoder_create();
  sink_t sa, sb;
  size_t pa = 0, pb = 0, na = sizeof(ts33_bit), nb = sizeof(ts6_bit);
  TASK_CHECK(a != NULL && b != NULL);
  sink_reset(&sa);
  sink_reset(&sb);
  while (pa < na || pb < nb) {
    if (pa < na) {
      size_t c = na - pa < 137 ? na - pa : 137;
      TASK_CHECK(push_bytes(a, ts33_bit + pa, c, &sa) == 0);
      pa += c;
    }
    if (pb < nb) {
      size_t c = nb - pb < 61 ? nb - pb : 61;
      TASK_CHECK(push_bytes(b, ts6_bit + pb, c, &sb) == 0);
      pb += c;
    }
  }
  TASK_CHECK(finish_and_drain(a, &sa) == 0);
  TASK_CHECK(finish_and_drain(b, &sb) == 0);
  TASK_CHECK(sa.frames == TS33_FRAMES && sb.frames == TS6_FRAMES);
  TASK_CHECK(sa.bad == 0 && sb.bad == 0);
  TASK_CHECK(sa.hash == TS33_HASH);
  TASK_CHECK(sb.hash == TS6_HASH);
  thor_decoder_destroy(a);
  thor_decoder_destroy(b);
  return 0;
}

const struct task_case task_cases[] = {
  {"chunks", "whole_buffer", case_chunks_whole_buffer},
  {"chunks", "byte_by_byte", case_chunks_byte_by_byte},
  {"chunks", "odd_sizes", case_chunks_odd_sizes},
  {"chunks", "all_two_segment_splits", case_chunks_all_two_segment_splits},
  {"chunks", "sampled_splits_33", case_chunks_sampled_splits_33},
  {"backpressure", "long_stall", case_backpressure_long_stall},
  {"backpressure", "finish_with_pending", case_backpressure_finish_with_pending},
  {"backpressure", "frames_before_finish", case_backpressure_frames_before_finish},
  {"lifecycle", "truncated_end", case_lifecycle_truncated_end},
  {"lifecycle", "post_finish", case_lifecycle_post_finish},
  {"lifecycle", "bad_length_prefix", case_lifecycle_bad_length_prefix},
  {"lifecycle", "fresh_and_null", case_lifecycle_fresh_and_null},
  {"lifecycle", "interleaved_instances", case_lifecycle_interleaved_instances},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
