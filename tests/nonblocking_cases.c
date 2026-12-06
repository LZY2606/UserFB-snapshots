/* Nonblocking encoding test cases for libopusenc.
   Registered through task_support/check.h in three groups: consume, pages,
   finish. No main() is defined here; task_support/driver.c drives the cases. */
#include "check.h"
#include "opusenc.h"
#include "ogg_check.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>

#define LOOP_GUARD 200000

/* Deterministic, non-zero PCM so every encode and every resampled sample is
   reproducible across the blocking and nonblocking paths. */
static void gen_pcm(opus_int16 *pcm, int frames, int channels) {
  int i, c;
  for (i = 0; i < frames; i++)
    for (c = 0; c < channels; c++)
      pcm[i*channels+c] = (opus_int16)(
          8000.0*sin(0.013*i + 0.7*c) + 1000*((i+c) & 7) + 37*(c+1));
}

struct test_cfg {
  int rate;
  int channels;
  int family;
  int frames;
  int frame_req;       /* 0 keeps the default 20 ms frame */
  int decision_delay;  /* -1 keeps the default */
  int muxing_delay;    /* -1 keeps the default */
  int serial;
};

/* Sink with fully scripted, deterministic backpressure.
   - refuse_pages[]: accepted-page counts at which the next presented page is
     refused exactly once (covers header/mid/EOS-position pauses),
   - refuse_calls[]: 1-based write-call indices refused (covers consecutive
     refusals of the same page and periodic single refusals),
   - block_eos: every EOS presentation is refused until eos_released,
   - permanent_after: a negative permanent failure after N accepted pages
     (-1 disables it),
   - close_fail: the close callback reports failure. */
struct nb_sink {
  unsigned char *data;
  size_t size;
  int closes;
  int write_calls;
  int accepted;
  const int *refuse_pages;
  int refuse_pages_count;
  int refuse_pages_idx;
  const int *refuse_calls;
  int refuse_calls_count;
  int block_eos;
  int eos_released;
  int permanent_after;
  int close_fail;
};

static int sink_write(void *opaque, const unsigned char *p, opus_int32 n) {
  struct nb_sink *s = (struct nb_sink *)opaque;
  int is_eos = (p[5] & 4) != 0;
  unsigned char *next;
  s->write_calls++;
  if (s->permanent_after >= 0 && s->accepted >= s->permanent_after)
    return -7;
  if (s->block_eos && is_eos && !s->eos_released)
    return 1;
  if (s->refuse_pages_idx < s->refuse_pages_count
      && s->accepted == s->refuse_pages[s->refuse_pages_idx]) {
    s->refuse_pages_idx++;
    return 1;
  }
  {
    int i;
    for (i = 0; i < s->refuse_calls_count; i++)
      if (s->refuse_calls[i] == s->write_calls)
        return 1;
  }
  if (n < 0) return -1;
  next = realloc(s->data, s->size + (size_t)n);
  if (next == NULL) return -1;
  s->data = next;
  memcpy(s->data + s->size, p, (size_t)n);
  s->size += (size_t)n;
  s->accepted++;
  return 0;
}

static int sink_close(void *opaque) {
  struct nb_sink *s = (struct nb_sink *)opaque;
  s->closes++;
  return s->close_fail ? 1 : 0;
}

struct packet_counter { int count; };
static void count_packet(void *opaque, const unsigned char *packet,
    opus_int32 len, opus_uint32 flags) {
  (void)packet; (void)len; (void)flags;
  ((struct packet_counter *)opaque)->count++;
}

static void apply_cfg(OggOpusEnc *enc, const struct test_cfg *cf) {
  (void)ope_encoder_ctl(enc, OPE_SET_SERIALNO(cf->serial));
  if (cf->frame_req)
    (void)ope_encoder_ctl(enc, OPUS_SET_EXPERT_FRAME_DURATION(cf->frame_req));
  if (cf->decision_delay >= 0)
    (void)ope_encoder_ctl(enc, OPE_SET_DECISION_DELAY(cf->decision_delay));
  if (cf->muxing_delay >= 0)
    (void)ope_encoder_ctl(enc, OPE_SET_MUXING_DELAY(cf->muxing_delay));
}

/* Synchronous reference encode with the ordinary blocking callback API. */
static int run_baseline(const struct test_cfg *cf, const opus_int16 *pcm,
    struct capture *cap, struct packet_counter *pk) {
  OpusEncCallbacks cb = { capture_write, capture_close };
  OggOpusComments *co = ope_comments_create();
  int err;
  OggOpusEnc *enc = ope_encoder_create_callbacks(&cb, cap, co,
      cf->rate, cf->channels, cf->family, &err);
  TASK_CHECK(enc != NULL && err == OPE_OK);
  apply_cfg(enc, cf);
  (void)ope_encoder_ctl(enc, OPE_SET_PACKET_CALLBACK(count_packet, pk));
  TASK_CHECK(ope_encoder_write(enc, pcm, cf->frames) == OPE_OK);
  TASK_CHECK(ope_encoder_drain(enc) == OPE_OK);
  TASK_CHECK(cap->closes == 1);
  ope_encoder_destroy(enc);
  ope_comments_destroy(co);
  return 0;
}

/* Drives a nonblocking encoder to completion with the given chunk size and
   sink. Reports the total PCM consumed per channel. */
static int run_nonblocking(const struct test_cfg *cf, const opus_int16 *pcm,
    struct nb_sink *sink, struct packet_counter *pk, int chunk, int use_float,
    int *total_consumed) {
  OpusEncCallbacks cb = { sink_write, sink_close };
  OggOpusComments *co = ope_comments_create();
  int err;
  int sent = 0;
  int guard = 0;
  int rc;
  OggOpusEnc *enc = ope_encoder_create_callbacks(&cb, sink, co,
      cf->rate, cf->channels, cf->family, &err);
  TASK_CHECK(enc != NULL && err == OPE_OK);
  apply_cfg(enc, cf);
  (void)ope_encoder_ctl(enc, OPE_SET_PACKET_CALLBACK(count_packet, pk));
  TASK_CHECK(ope_encoder_enable_nonblocking(enc) == OPE_OK);

  if (use_float) {
    float *f = malloc(sizeof(float)*(cf->frames ? cf->frames : 1)*cf->channels);
    int i;
    TASK_CHECK(f != NULL);
    for (i = 0; i < cf->frames*cf->channels; i++)
      f[i] = pcm[i]/32768.0f;
    while (sent < cf->frames) {
      int n = chunk < cf->frames-sent ? chunk : cf->frames-sent;
      int used = -1;
      rc = ope_encoder_write_float_some(enc, f + sent*cf->channels, n, &used);
      TASK_CHECK(rc == OPE_OK || rc == OPE_WOULD_BLOCK);
      TASK_CHECK(used >= 0 && used <= n);
      sent += used;
      if (rc == OPE_WOULD_BLOCK)
        TASK_CHECK(ope_encoder_resume(enc) >= 0);
      if (++guard > LOOP_GUARD) TASK_CHECK(0);
    }
    free(f);
  } else {
    while (sent < cf->frames) {
      int n = chunk < cf->frames-sent ? chunk : cf->frames-sent;
      int used = -1;
      rc = ope_encoder_write_some(enc, pcm + sent*cf->channels, n, &used);
      TASK_CHECK(rc == OPE_OK || rc == OPE_WOULD_BLOCK);
      TASK_CHECK(used >= 0 && used <= n);
      sent += used;
      if (rc == OPE_WOULD_BLOCK)
        TASK_CHECK(ope_encoder_resume(enc) >= 0);
      if (++guard > LOOP_GUARD) TASK_CHECK(0);
    }
  }
  TASK_CHECK(sent == cf->frames);
  *total_consumed = sent;

  guard = 0;
  while (1) {
    rc = ope_encoder_drain_nonblocking(enc);
    if (rc == OPE_OK) break;
    TASK_CHECK(rc == OPE_WOULD_BLOCK);
    /* A scripted EOS block is released after its first refusal. */
    sink->eos_released = 1;
    rc = ope_encoder_resume(enc);
    TASK_CHECK(rc == OPE_OK || rc == OPE_WOULD_BLOCK);
    if (++guard > LOOP_GUARD) TASK_CHECK(0);
  }
  /* Completion is idempotent and close happens exactly once. */
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_resume(enc) == OPE_OK);
  TASK_CHECK(sink->closes == 1);
  ope_encoder_destroy(enc);
  ope_comments_destroy(co);
  return 0;
}

/* Independent Ogg CRC (polynomial 0x04c11db7), computed with the CRC field
   zeroed, exactly as a demuxer would validate the page. */
static uint32_t page_crc(const unsigned char *p, size_t len) {
  uint32_t crc = 0;
  size_t i;
  int j;
  for (i = 0; i < len; i++) {
    unsigned char b = (i >= 22 && i < 26) ? 0 : p[i];
    crc ^= (uint32_t)b << 24;
    for (j = 0; j < 8; j++)
      crc = (crc << 1) ^ ((crc & 0x80000000U) ? 0x04c11db7U : 0);
  }
  return crc;
}

struct page_rec { uint32_t seq; uint32_t crc; uint64_t gran; int flags; };

/* Walks every page, validating magic, contiguous sequence numbers, CRCs and a
   single EOS flag on the final page. Returns the page count via *out_count. */
static int parse_pages(const unsigned char *d, size_t n,
    struct page_rec *rec, int cap, int *out_count) {
  size_t at = 0;
  int pno = 0;
  while (at < n) {
    int segs, h, i;
    size_t body = 0, len;
    if (n - at < 27 || memcmp(d + at, "OggS", 4) != 0) return 0;
    segs = d[at+26];
    h = 27 + segs;
    for (i = 0; i < segs; i++) body += d[at+27+i];
    len = (size_t)h + body;
    if (at + len > n) return 0;
    if (le32(d + at + 18) != (uint32_t)pno) return 0;
    if (page_crc(d + at, len) != le32(d + at + 22)) return 0;
    if (pno < cap) {
      rec[pno].seq = le32(d + at + 18);
      rec[pno].crc = le32(d + at + 22);
      rec[pno].gran = le64(d + at + 6);
      rec[pno].flags = d[at+5];
    }
    pno++;
    at += len;
  }
  if (pno < 1 || !(rec[pno-1].flags & 4)) return 0;
  {
    int i;
    for (i = 0; i < pno - 1; i++)
      if (rec[i].flags & 4) return 0;
  }
  *out_count = pno;
  return 1;
}

/* Full byte-for-byte comparison against the blocking reference under one
   backpressure script. */
static int expect_byte_identical(const struct test_cfg *cf, int chunk,
    int use_float, const int *refuse_pages, int rp_count,
    const int *refuse_calls, int rc_count, int block_eos) {
  opus_int16 *pcm = malloc(sizeof(opus_int16)*(cf->frames ? cf->frames : 1)*cf->channels);
  struct capture cap = {0};
  struct packet_counter base_pk = {0}, nb_pk = {0};
  struct nb_sink sink;
  struct page_rec rec[64];
  int page_count = 0;
  int consumed = 0;
  TASK_CHECK(pcm != NULL);
  gen_pcm(pcm, cf->frames, cf->channels);
  memset(&sink, 0, sizeof sink);
  sink.refuse_pages = refuse_pages;
  sink.refuse_pages_count = rp_count;
  sink.refuse_calls = refuse_calls;
  sink.refuse_calls_count = rc_count;
  sink.block_eos = block_eos;
  sink.permanent_after = -1;

  run_baseline(cf, pcm, &cap, &base_pk);
  TASK_CHECK(run_nonblocking(cf, pcm, &sink, &nb_pk, chunk, use_float,
      &consumed) == 0);
  TASK_CHECK(consumed == cf->frames);
  TASK_CHECK(sink.size == cap.size);
  if (sink.size == cap.size)
    TASK_CHECK(memcmp(sink.data, cap.data, cap.size) == 0);
  TASK_CHECK(nb_pk.count == base_pk.count);
  TASK_CHECK(parse_pages(sink.data, sink.size, rec, 64, &page_count));
  TASK_CHECK(page_count >= 2);
  TASK_CHECK(inspect_ogg(sink.data, sink.size,
      (cf->frames*48000 + cf->rate - 1)/cf->rate) == 0);
  free(pcm);
  free(cap.data);
  free(sink.data);
  return 0;
}

/* ============================== consume group ============================= */

static int case_consume_int16_prefix(void) {
  static const int refuse[] = {2, 5};
  struct test_cfg cf = { 44100, 2, 0, 4410, 0, -1, -1, 3001 };
  return expect_byte_identical(&cf, 7, 0, refuse, 2, NULL, 0, 0);
}

static int case_consume_float_prefix(void) {
  static const int calls[] = {3, 7};
  struct test_cfg cf = { 44100, 2, 0, 4410, 0, -1, -1, 3002 };
  return expect_byte_identical(&cf, 113, 1, NULL, 0, calls, 2, 0);
}

static int case_consume_one_frame_at_a_time(void) {
  struct test_cfg cf = { 44100, 2, 0, 1500, 0, -1, -1, 3003 };
  return expect_byte_identical(&cf, 1, 0, NULL, 0, NULL, 0, 0);
}

static int case_consume_zero_frame_calls(void) {
  OpusEncCallbacks cb;
  OggOpusComments *co = ope_comments_create();
  struct nb_sink sink;
  struct test_cfg cf = { 48000, 2, 0, 600, 0, -1, -1, 3004 };
  opus_int16 *pcm = malloc(sizeof(opus_int16)*600*2);
  OggOpusEnc *enc;
  int err, used = 0, rc;
  TASK_CHECK(pcm != NULL);
  gen_pcm(pcm, 600, 2);
  memset(&sink, 0, sizeof sink);
  sink.permanent_after = -1;
  cb.write = sink_write; cb.close = sink_close;
  enc = ope_encoder_create_callbacks(&cb, &sink, co, 48000, 2, 0, &err);
  TASK_CHECK(enc != NULL);
  (void)ope_encoder_ctl(enc, OPE_SET_SERIALNO(cf.serial));
  TASK_CHECK(ope_encoder_enable_nonblocking(enc) == OPE_OK);
  /* Zero-frame calls are legal with NULL PCM and must advance owned audio. */
  rc = ope_encoder_write_some(enc, NULL, 0, &used);
  TASK_CHECK(rc == OPE_OK && used == 0);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 600, &used) == OPE_OK);
  TASK_CHECK(used == 600);
  rc = ope_encoder_write_float_some(enc, NULL, 0, &used);
  TASK_CHECK(rc == OPE_OK && used == 0);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  /* After completion zero-frame calls stay legal and report zero. */
  rc = ope_encoder_write_some(enc, NULL, 0, &used);
  TASK_CHECK(rc == OPE_OK && used == 0);
  TASK_CHECK(sink.closes == 1);
  ope_encoder_destroy(enc);
  ope_comments_destroy(co);
  free(pcm);
  free(sink.data);
  return 0;
}

static int case_consume_bad_args_zero_consumed(void) {
  OpusEncCallbacks cb;
  OggOpusComments *co = ope_comments_create();
  struct nb_sink sink;
  opus_int16 pcm[20*2];
  float f[4];
  OggOpusEnc *enc;
  int err, used = 12345;
  memset(&sink, 0, sizeof sink);
  sink.permanent_after = -1;
  cb.write = sink_write; cb.close = sink_close;
  gen_pcm(pcm, 20, 2);
  enc = ope_encoder_create_callbacks(&cb, &sink, co, 48000, 2, 0, &err);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(ope_encoder_enable_nonblocking(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 20, NULL) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_write_float_some(enc, f, 2, NULL) == OPE_BAD_ARG);
  used = 12345;
  TASK_CHECK(ope_encoder_write_some(enc, NULL, 20, &used) == OPE_BAD_ARG);
  TASK_CHECK(used == 0);
  used = 12345;
  TASK_CHECK(ope_encoder_write_float_some(enc, NULL, 20, &used) == OPE_BAD_ARG);
  TASK_CHECK(used == 0);
  used = 12345;
  TASK_CHECK(ope_encoder_write_some(enc, pcm, -1, &used) == OPE_BAD_ARG);
  TASK_CHECK(used == 0);
  /* A valid call afterwards still works: the object kept its state. */
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 20, &used) == OPE_OK);
  TASK_CHECK(used == 20);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  TASK_CHECK(sink.closes == 1);
  ope_encoder_destroy(enc);
  ope_comments_destroy(co);
  free(sink.data);
  return 0;
}

static int case_consume_reject_then_recover(void) {
  OpusEncCallbacks cb;
  OggOpusComments *co = ope_comments_create();
  struct nb_sink sink;
  opus_int16 pcm[40*2];
  OggOpusEnc *enc;
  OggOpusComments *co2;
  int err, used;
  unsigned char *gp = NULL;
  opus_int32 gl = 0;
  memset(&sink, 0, sizeof sink);
  sink.permanent_after = -1;
  cb.write = sink_write; cb.close = sink_close;
  gen_pcm(pcm, 40, 2);
  enc = ope_encoder_create_callbacks(&cb, &sink, co, 48000, 2, 0, &err);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(ope_encoder_enable_nonblocking(enc) == OPE_OK);
  /* Old entry points are explicitly refused and leave the scene intact. */
  TASK_CHECK(ope_encoder_write(enc, pcm, 40) == OPE_UNIMPLEMENTED);
  TASK_CHECK(ope_encoder_write_float(enc, (float[4]){0}, 2) == OPE_UNIMPLEMENTED);
  TASK_CHECK(ope_encoder_get_page(enc, &gp, &gl, 0) == OPE_UNIMPLEMENTED);
  TASK_CHECK(ope_encoder_drain(enc) == OPE_UNIMPLEMENTED);
  TASK_CHECK(ope_encoder_flush_header(enc) == OPE_UNIMPLEMENTED);
  co2 = ope_comments_create();
  TASK_CHECK(ope_encoder_chain_current(enc, co2) == OPE_UNIMPLEMENTED);
  TASK_CHECK(ope_encoder_continue_new_callbacks(enc, NULL, co2) == OPE_UNIMPLEMENTED);
  ope_comments_destroy(co2);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 40, &used) == OPE_OK);
  TASK_CHECK(used == 40);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  TASK_CHECK(sink.closes == 1);
  ope_encoder_destroy(enc);
  ope_comments_destroy(co);
  free(sink.data);
  return 0;
}

static int case_consume_enable_rejects_unchanged(void) {
  OpusEncCallbacks cb = { capture_write, capture_close };
  OggOpusComments *co = ope_comments_create();
  struct capture cap = {0};
  int err;
  OggOpusEnc *pull = ope_encoder_create_pull(co, 48000, 2, 0, &err);
  TASK_CHECK(pull != NULL);
  TASK_CHECK(ope_encoder_enable_nonblocking(pull) == OPE_UNIMPLEMENTED);
  TASK_CHECK(ope_encoder_enable_nonblocking(NULL) == OPE_BAD_ARG);
  ope_encoder_destroy(pull);
  /* Unsupported mapping and channel count; failure must leave the object
     usable through the regular API. */
  {
    opus_int16 pcm[60*2];
    OggOpusEnc *e = ope_encoder_create_callbacks(&cb, &cap, co, 48000, 2, 255, &err);
    gen_pcm(pcm, 60, 2);
    TASK_CHECK(e != NULL);
    TASK_CHECK(ope_encoder_enable_nonblocking(e) == OPE_UNIMPLEMENTED);
    /* This build cannot drain family 255, but writes and the rejection are
       well defined and the object stays alive. */
    TASK_CHECK(ope_encoder_write(e, pcm, 60) == OPE_OK);
    ope_encoder_destroy(e);
  }
  free(cap.data);
  ope_comments_destroy(co);
  return 0;
}

/* =============================== pages group ============================== */

static int case_pages_pause_header_mid_eos(void) {
  static const int header_pause[] = {0};
  static const int mid_pause[] = {1};
  struct test_cfg cf = { 44100, 2, 0, 4410, 0, -1, -1, 4001 };
  TASK_CHECK(expect_byte_identical(&cf, 113, 0, header_pause, 1, NULL, 0, 0)
      == 0);
  TASK_CHECK(expect_byte_identical(&cf, 113, 0, mid_pause, 1, NULL, 0, 0) == 0);
  /* Refuse every EOS presentation until the test releases it. */
  TASK_CHECK(expect_byte_identical(&cf, 113, 0, NULL, 0, NULL, 0, 1) == 0);
  return 0;
}

static int case_pages_consecutive_pauses(void) {
  /* Calls 2 and 3 both refuse: the same page is presented three times and its
     bytes must stay identical. */
  static const int calls[] = {2, 3};
  struct test_cfg cf = { 44100, 2, 0, 4410, 0, -1, -1, 4002 };
  return expect_byte_identical(&cf, 7, 0, NULL, 0, calls, 2, 0);
}

static int case_pages_chunk_sizes_match(void) {
  struct test_cfg cf = { 44100, 2, 0, 4410, 0, -1, -1, 4003 };
  static const int calls[] = {4};
  TASK_CHECK(expect_byte_identical(&cf, 1, 0, NULL, 0, calls, 1, 0) == 0);
  TASK_CHECK(expect_byte_identical(&cf, 7, 1, NULL, 0, calls, 1, 0) == 0);
  TASK_CHECK(expect_byte_identical(&cf, 113, 0, NULL, 0, calls, 1, 0) == 0);
  return 0;
}

static int case_pages_60ms_and_delays(void) {
  struct test_cfg cf = { 48000, 2, 0, 3000, OPUS_FRAMESIZE_60_MS, 9600, 19200,
      4004 };
  static const int pages[] = {0, 2};
  return expect_byte_identical(&cf, 53, 0, pages, 2, NULL, 0, 0);
}

static int case_pages_resample_44100(void) {
  struct test_cfg cf = { 44100, 2, 0, 4410, OPUS_FRAMESIZE_20_MS, -1, -1, 4005 };
  static const int calls[] = {2, 6, 10};
  return expect_byte_identical(&cf, 37, 1, NULL, 0, calls, 3, 0);
}

static int case_pages_short_and_zero(void) {
  struct test_cfg one = { 44100, 2, 0, 1, 0, -1, -1, 4006 };
  struct test_cfg zero = { 48000, 2, 0, 0, 0, -1, -1, 4007 };
  static const int calls[] = {2};
  TASK_CHECK(expect_byte_identical(&one, 1, 0, NULL, 0, calls, 1, 1) == 0);
  TASK_CHECK(expect_byte_identical(&zero, 1, 0, NULL, 0, calls, 1, 0) == 0);
  return 0;
}

/* ============================== finish group ============================== */

static int case_finish_drain_closes_input(void) {
  OpusEncCallbacks cb;
  OggOpusComments *co = ope_comments_create();
  struct nb_sink sink;
  opus_int16 pcm[300*2];
  OggOpusEnc *enc;
  int err, used;
  memset(&sink, 0, sizeof sink);
  sink.permanent_after = -1;
  cb.write = sink_write; cb.close = sink_close;
  gen_pcm(pcm, 300, 2);
  enc = ope_encoder_create_callbacks(&cb, &sink, co, 48000, 2, 0, &err);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(ope_encoder_enable_nonblocking(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 300, &used) == OPE_OK);
  /* Before draining, resume does not close the input. */
  TASK_CHECK(ope_encoder_resume(enc) == OPE_OK);
  TASK_CHECK(sink.closes == 0);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  /* The first drain closed the input; non-empty PCM is rejected now. */
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 1, &used) == OPE_TOO_LATE);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_resume(enc) == OPE_OK);
  TASK_CHECK(sink.closes == 1);
  ope_encoder_destroy(enc);
  ope_comments_destroy(co);
  free(sink.data);
  return 0;
}

static int case_finish_pause_at_eos(void) {
  OpusEncCallbacks cb;
  OggOpusComments *co = ope_comments_create();
  struct nb_sink sink;
  opus_int16 pcm[500*2];
  OggOpusEnc *enc;
  int err, used, rc, guard = 0;
  memset(&sink, 0, sizeof sink);
  sink.permanent_after = -1;
  sink.block_eos = 1;
  cb.write = sink_write; cb.close = sink_close;
  gen_pcm(pcm, 500, 2);
  enc = ope_encoder_create_callbacks(&cb, &sink, co, 48000, 2, 0, &err);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(ope_encoder_enable_nonblocking(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 500, &used) == OPE_OK);
  /* The EOS page is stuck: repeated drain keeps reporting WOULD_BLOCK. */
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_WOULD_BLOCK);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_WOULD_BLOCK);
  TASK_CHECK(sink.closes == 0);
  sink.eos_released = 1;
  while (1) {
    rc = ope_encoder_drain_nonblocking(enc);
    if (rc == OPE_OK) break;
    TASK_CHECK(rc == OPE_WOULD_BLOCK);
    TASK_CHECK(ope_encoder_resume(enc) == OPE_OK
        || ope_encoder_resume(enc) == OPE_WOULD_BLOCK);
    if (++guard > LOOP_GUARD) TASK_CHECK(0);
  }
  TASK_CHECK(sink.closes == 1);
  TASK_CHECK(inspect_ogg(sink.data, sink.size, 500) == 0);
  ope_encoder_destroy(enc);
  ope_comments_destroy(co);
  free(sink.data);
  return 0;
}

static int case_finish_permanent_write_sticky(void) {
  OpusEncCallbacks cb;
  OggOpusComments *co = ope_comments_create();
  struct nb_sink sink;
  opus_int16 pcm[800*2];
  OggOpusEnc *enc;
  int err, used, calls_before;
  memset(&sink, 0, sizeof sink);
  sink.permanent_after = 1; /* second presented page fails permanently */
  cb.write = sink_write; cb.close = sink_close;
  gen_pcm(pcm, 800, 2);
  enc = ope_encoder_create_callbacks(&cb, &sink, co, 44100, 2, 0, &err);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(ope_encoder_enable_nonblocking(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 800, &used) == OPE_WRITE_FAIL);
  calls_before = sink.write_calls;
  TASK_CHECK(ope_encoder_resume(enc) == OPE_WRITE_FAIL);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_WRITE_FAIL);
  /* Sticky: the write callback is never invoked again. */
  TASK_CHECK(sink.write_calls == calls_before);
  TASK_CHECK(sink.closes == 0);
  ope_encoder_destroy(enc);
  TASK_CHECK(sink.closes <= 1);
  ope_comments_destroy(co);
  free(sink.data);
  return 0;
}

static int case_finish_close_failure_once(void) {
  OpusEncCallbacks cb;
  OggOpusComments *co = ope_comments_create();
  struct nb_sink sink;
  opus_int16 pcm[400*2];
  OggOpusEnc *enc;
  int err, used;
  memset(&sink, 0, sizeof sink);
  sink.permanent_after = -1;
  sink.close_fail = 1;
  cb.write = sink_write; cb.close = sink_close;
  gen_pcm(pcm, 400, 2);
  enc = ope_encoder_create_callbacks(&cb, &sink, co, 48000, 2, 0, &err);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(ope_encoder_enable_nonblocking(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 400, &used) == OPE_OK);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_CLOSE_FAIL);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_CLOSE_FAIL);
  TASK_CHECK(ope_encoder_resume(enc) == OPE_CLOSE_FAIL);
  /* close ran exactly once and is never retried. */
  TASK_CHECK(sink.closes == 1);
  ope_encoder_destroy(enc);
  TASK_CHECK(sink.closes == 1);
  ope_comments_destroy(co);
  free(sink.data);
  return 0;
}

static int case_finish_two_instances_interleaved(void) {
  OpusEncCallbacks cb;
  OggOpusComments *co1 = ope_comments_create();
  OggOpusComments *co2 = ope_comments_create();
  struct nb_sink s1, s2;
  opus_int16 p1[1000*2], p2[700*2];
  OggOpusEnc *e1, *e2;
  int err, i1 = 0, i2 = 0, guard = 0;
  memset(&s1, 0, sizeof s1);
  memset(&s2, 0, sizeof s2);
  s1.permanent_after = s2.permanent_after = -1;
  s1.block_eos = 1; /* EOS of the first stream is held for a while. */
  cb.write = sink_write; cb.close = sink_close;
  gen_pcm(p1, 1000, 2);
  gen_pcm(p2, 700, 2);
  e1 = ope_encoder_create_callbacks(&cb, &s1, co1, 44100, 2, 0, &err);
  e2 = ope_encoder_create_callbacks(&cb, &s2, co2, 48000, 2, 0, &err);
  TASK_CHECK(e1 != NULL && e2 != NULL);
  (void)ope_encoder_ctl(e1, OPE_SET_SERIALNO(5001));
  (void)ope_encoder_ctl(e2, OPE_SET_SERIALNO(5002));
  TASK_CHECK(ope_encoder_enable_nonblocking(e1) == OPE_OK);
  TASK_CHECK(ope_encoder_enable_nonblocking(e2) == OPE_OK);
  while (i1 < 1000 || i2 < 700) {
    if (i1 < 1000) {
      int n = 37 < 1000-i1 ? 37 : 1000-i1, used = -1;
      int rc = ope_encoder_write_some(e1, p1 + i1*2, n, &used);
      TASK_CHECK(rc >= 0);
      if (used == 0) TASK_CHECK(ope_encoder_resume(e1) >= 0);
      i1 += used;
    }
    if (i2 < 700) {
      int n = 23 < 700-i2 ? 23 : 700-i2, used = -1;
      int rc = ope_encoder_write_some(e2, p2 + i2*2, n, &used);
      TASK_CHECK(rc >= 0);
      if (used == 0) TASK_CHECK(ope_encoder_resume(e2) >= 0);
      i2 += used;
    }
    if (++guard > LOOP_GUARD) TASK_CHECK(0);
  }
  /* e1's EOS is blocked; e2 can still finish independently. */
  TASK_CHECK(ope_encoder_drain_nonblocking(e1) == OPE_WOULD_BLOCK);
  TASK_CHECK(ope_encoder_drain_nonblocking(e2) == OPE_OK);
  TASK_CHECK(s2.closes == 1);
  TASK_CHECK(inspect_ogg(s2.data, s2.size, 700) == 0);
  s1.eos_released = 1;
  {
    int rc, g = 0;
    while ((rc = ope_encoder_drain_nonblocking(e1)) == OPE_WOULD_BLOCK) {
      TASK_CHECK(ope_encoder_resume(e1) == OPE_OK
          || ope_encoder_resume(e1) == OPE_WOULD_BLOCK);
      if (++g > LOOP_GUARD) TASK_CHECK(0);
    }
    TASK_CHECK(rc == OPE_OK);
  }
  TASK_CHECK(s1.closes == 1 && s2.closes == 1);
  TASK_CHECK(inspect_ogg(s1.data, s1.size, 1089) == 0);
  ope_encoder_destroy(e1);
  ope_encoder_destroy(e2);
  ope_comments_destroy(co1);
  ope_comments_destroy(co2);
  free(s1.data);
  free(s2.data);
  return 0;
}

static int case_finish_legacy_sync_errors(void) {
  OpusEncCallbacks cb = { capture_write, capture_close };
  OggOpusComments *co = ope_comments_create();
  struct capture cap = {0};
  opus_int16 pcm[100*2];
  OggOpusEnc *enc;
  unsigned char *page = NULL;
  opus_int32 len = 0;
  int err;
  gen_pcm(pcm, 100, 2);
  /* Legacy synchronous error semantics must be unchanged when nonblocking
     mode was never enabled. */
  enc = ope_encoder_create_callbacks(&cb, &cap, co, 48000, 2, 0, &err);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(ope_encoder_write(enc, pcm, -1) == OPE_BAD_ARG);
  /* Pull-style get_page on a callback encoder reports nothing available. */
  TASK_CHECK(ope_encoder_get_page(enc, &page, &len, 0) == 0);
  TASK_CHECK(ope_encoder_write(enc, pcm, 100) == OPE_OK);
  TASK_CHECK(ope_encoder_drain(enc) == OPE_OK);
  /* Any further write after draining is too late. */
  TASK_CHECK(ope_encoder_write(enc, pcm, 1) == OPE_TOO_LATE);
  TASK_CHECK(cap.closes == 1);
  ope_encoder_destroy(enc);
  ope_comments_destroy(co);
  free(cap.data);
  return 0;
}

const struct task_case task_cases[] = {
  { "consume", "int16_prefix",              case_consume_int16_prefix },
  { "consume", "float_prefix",              case_consume_float_prefix },
  { "consume", "one_frame_chunks",          case_consume_one_frame_at_a_time },
  { "consume", "zero_frame_calls",          case_consume_zero_frame_calls },
  { "consume", "bad_args_zero_consumed",    case_consume_bad_args_zero_consumed },
  { "consume", "reject_then_recover",       case_consume_reject_then_recover },
  { "consume", "enable_rejects_unchanged",  case_consume_enable_rejects_unchanged },
  { "pages", "pause_header_mid_eos",        case_pages_pause_header_mid_eos },
  { "pages", "consecutive_pauses",          case_pages_consecutive_pauses },
  { "pages", "chunk_sizes_match",           case_pages_chunk_sizes_match },
  { "pages", "frame60ms_and_delays",        case_pages_60ms_and_delays },
  { "pages", "resample_44100_to_48000",     case_pages_resample_44100 },
  { "pages", "short_and_zero_recordings",   case_pages_short_and_zero },
  { "finish", "drain_closes_input",         case_finish_drain_closes_input },
  { "finish", "pause_at_eos",               case_finish_pause_at_eos },
  { "finish", "permanent_write_sticky",     case_finish_permanent_write_sticky },
  { "finish", "close_failure_once",         case_finish_close_failure_once },
  { "finish", "two_instances_interleaved",  case_finish_two_instances_interleaved },
  { "finish", "legacy_sync_error_behavior", case_finish_legacy_sync_errors },
};

const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
