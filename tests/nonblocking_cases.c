/* Non-blocking encoding test cases.
   Registered through TASK_CHECK in three groups: consume, pages, finish.
   There is deliberately no main() here: task_support/driver.c drives the
   registered cases. Everything uses only C and the standard library. */

#include "opusenc.h"
#include "check.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_RATE 44100
#define TEST_RATE_OUT 48000
#define TEST_CHANNELS 2
#define TEST_FRAMES 4410
#define TEST_SERIAL 23002
#define MAX_PAGE 65536

/* ----------------------------------------------------------------------- */
/* Deterministic, non-zero PCM.                                            */
/* ----------------------------------------------------------------------- */

static void make_pcm16(opus_int16 *pcm, int frames, int channels) {
  int i, c;
  for (i = 0; i < frames; i++) {
    for (c = 0; c < channels; c++) {
      double v = 9000.0*sin(0.071*i + 0.37*c) + 3000.0*cos(0.019*i + 1.7*c);
      long q = (long)floor(v + (c ? 137.0 : -91.0));
      if (q > 32767) q = 32767;
      if (q < -32768) q = -32768;
      pcm[i*channels + c] = (opus_int16)q;
    }
  }
}

static void make_pcm_float(float *pcm, const opus_int16 *src, int total) {
  int i;
  for (i = 0; i < total; i++) pcm[i] = (float)((1.0/32768.0)*src[i]);
}

/* ----------------------------------------------------------------------- */
/* Test output sink: a bounded queue with scripted, resumable refusals.    */
/* ----------------------------------------------------------------------- */

struct sink {
  unsigned char *data;
  size_t size;
  int closes;
  int write_calls;
  /* 1-based delivery-attempt indices that temporarily refuse. */
  int block_at[32];
  int block_n;
  int refuse_budget[32];
  int cur_refusing;
  int cur_budget;
  /* Sticky permanent failure at this delivery-attempt index (0 = never). */
  int fail_at;
  int failed;
  int close_fail;
  /* Bytes of the page currently being refused, for retry identity checks. */
  int have_pending;
  int pending_len;
  unsigned char pending[MAX_PAGE];
  int retries_checked;
  int retries_ok;
  /* Write attempts observed during the most recent public API call. */
  int call_mark;
  int writes_this_call;
  int refusals_this_call;
  /* Distinct pages accepted, in delivery order. */
  int accepted_pages;
};

static int sink_write(void *opaque, const unsigned char *ptr, opus_int32 len) {
  struct sink *s = (struct sink *)opaque;
  unsigned char *next;
  int i;
  s->write_calls++;
  s->writes_this_call++;
  if (len <= 0 || len > MAX_PAGE) return -1;
  /* A retry must present the exact page bytes refused earlier. */
  if (s->have_pending) {
    s->retries_checked++;
    if (len == s->pending_len && !memcmp(ptr, s->pending, (size_t)len)) s->retries_ok++;
  }
  if (s->fail_at && s->write_calls >= s->fail_at) {
    s->failed = 1;
    return -4;
  }
  if (s->cur_refusing) {
    if (!s->have_pending) {
      memcpy(s->pending, ptr, (size_t)len);
      s->pending_len = len;
      s->have_pending = 1;
    }
    s->cur_budget--;
    if (s->cur_budget <= 0) s->cur_refusing = 0;
    s->refusals_this_call++;
    return 1;
  }
  for (i = 0; i < s->block_n; i++) {
    if (s->write_calls == s->block_at[i]) {
      memcpy(s->pending, ptr, (size_t)len);
      s->pending_len = len;
      s->have_pending = 1;
      s->cur_refusing = 1;
      s->cur_budget = s->refuse_budget[i];
      s->cur_budget--;
      if (s->cur_budget <= 0) s->cur_refusing = 0;
      s->refusals_this_call++;
      return 1;
    }
  }
  s->have_pending = 0;
  next = realloc(s->data, s->size + (size_t)len);
  if (!next) return -1;
  memcpy(next + s->size, ptr, (size_t)len);
  s->data = next;
  s->size += (size_t)len;
  s->accepted_pages++;
  return 0;
}

static int sink_close(void *opaque) {
  struct sink *s = (struct sink *)opaque;
  s->closes++;
  return s->close_fail ? 1 : 0;
}

static void sink_init(struct sink *s) {
  memset(s, 0, sizeof(*s));
}

static void sink_free(struct sink *s) {
  free(s->data);
  s->data = NULL;
  s->size = 0;
}

static void sink_mark_call(struct sink *s) {
  s->call_mark = s->write_calls;
  s->writes_this_call = 0;
  s->refusals_this_call = 0;
}

struct pkt_counter { int packets; };

static void count_packet(void *opaque, const unsigned char *packet, opus_int32 len, opus_uint32 flags) {
  struct pkt_counter *p = (struct pkt_counter *)opaque;
  (void)packet;
  (void)len;
  (void)flags;
  p->packets++;
}

/* ----------------------------------------------------------------------- */
/* Independent Ogg page reader.                                             */
/* ----------------------------------------------------------------------- */

struct page_info {
  uint32_t seq;
  uint32_t crc;
  uint64_t granule;
  int flags;
  int segments;
  size_t offset;
  size_t length;
};

static uint32_t rd_le32(const unsigned char *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const unsigned char *p) {
  uint64_t v = 0;
  int i;
  for (i = 7; i >= 0; i--) v = (v << 8) | p[i];
  return v;
}

static uint32_t ogg_crc(const unsigned char *p, size_t len) {
  uint32_t crc = 0;
  size_t i;
  int j;
  for (i = 0; i < len; i++) {
    unsigned char b = (i >= 22 && i < 26) ? 0 : p[i];
    crc ^= (uint32_t)b << 24;
    for (j = 0; j < 8; j++) crc = (crc << 1) ^ ((crc & 0x80000000U) ? 0x04c11db7U : 0);
  }
  return crc;
}

/* Parses all pages, checks framing, CRCs and sequence numbering. */
static int parse_pages(const unsigned char *data, size_t size, struct page_info *out, int max_pages,
    int *page_count, int *packet_count, uint32_t *preskip) {
  size_t at = 0;
  int pages = 0;
  int packets = 0;
  int open_packet = 0;
  *preskip = 0;
  while (at < size) {
    size_t h, body = 0, n, i;
    size_t body_at;
    if (size - at < 27 || memcmp(data + at, "OggS", 4)) return -1;
    h = 27 + data[at + 26];
    if (size - at < h) return -1;
    for (i = 27; i < h; i++) body += data[at + i];
    n = h + body;
    if (size - at < n) return -1;
    body_at = at + h;
    if (pages >= max_pages) return -2;
    if (rd_le32(data + at + 18) != (uint32_t)pages) return -3;
    if (ogg_crc(data + at, n) != rd_le32(data + at + 22)) return -4;
    out[pages].seq = rd_le32(data + at + 18);
    out[pages].crc = rd_le32(data + at + 22);
    out[pages].granule = rd_le64(data + at + 6);
    out[pages].flags = data[at + 5];
    out[pages].segments = data[at + 26];
    out[pages].offset = at;
    out[pages].length = n;
    for (i = 27; i < h; i++) {
      open_packet = 1;
      if (data[at + i] < 255) {
        packets++;
        open_packet = 0;
        /* The first completed packet is OpusHead; preskip is at bytes 10-11.
           It always starts at the first page's body. */
        if (packets == 1)
          *preskip = (uint32_t)data[body_at + 10] | ((uint32_t)data[body_at + 11] << 8);
      }
    }
    pages++;
    at += n;
  }
  if (open_packet) return -5;
  *page_count = pages;
  *packet_count = packets;
  return 0;
}

/* ----------------------------------------------------------------------- */
/* Encoder construction and reference blocking output.                      */
/* ----------------------------------------------------------------------- */

struct enc_opts {
  int rate;
  int channels;
  int family;
  int frame_request;
  int decision_delay;
  int muxing_delay;
};

static OggOpusEnc *make_nb_encoder(const struct enc_opts *o, struct sink *s,
    struct pkt_counter *pc, int enable) {
  int err = 0;
  OpusEncCallbacks cb = { sink_write, sink_close };
  OggOpusComments *comments = ope_comments_create();
  OggOpusEnc *enc = ope_encoder_create_callbacks(&cb, s, comments, o->rate, o->channels,
      o->family, &err);
  if (enc == NULL || err != OPE_OK) return NULL;
  if (ope_encoder_ctl(enc, OPE_SET_SERIALNO(TEST_SERIAL)) != OPE_OK) return NULL;
  if (o->frame_request &&
      ope_encoder_ctl(enc, OPUS_SET_EXPERT_FRAME_DURATION(o->frame_request)) != OPE_OK)
    return NULL;
  if (o->decision_delay >= 0 &&
      ope_encoder_ctl(enc, OPE_SET_DECISION_DELAY(o->decision_delay)) != OPE_OK)
    return NULL;
  if (o->muxing_delay >= 0 &&
      ope_encoder_ctl(enc, OPE_SET_MUXING_DELAY(o->muxing_delay)) != OPE_OK)
    return NULL;
  if (pc && ope_encoder_ctl(enc, OPE_SET_PACKET_CALLBACK(count_packet, pc)) != OPE_OK)
    return NULL;
  if (enable && ope_encoder_enable_nonblocking(enc) != OPE_OK) return NULL;
  return enc;
}

/* Produces the reference byte stream with the legacy blocking API. */
static int blocking_reference(const struct enc_opts *o, const opus_int16 *pcm, int frames,
    struct sink *s, struct pkt_counter *pc) {
  OggOpusEnc *enc = make_nb_encoder(o, s, pc, 0);
  TASK_CHECK(ope_encoder_write(enc, pcm, frames) == OPE_OK);
  TASK_CHECK(ope_encoder_drain(enc) == OPE_OK);
  ope_encoder_destroy(enc);
  TASK_CHECK(s->closes == 1);
  return 0;
}

/* Finalization styles: drive blocked pages through resume or by repeating
   drain_nonblocking, both of which must be equivalent. */
enum finish_style { FINISH_WITH_RESUME, FINISH_WITH_REPEAT_DRAIN };

static int finish_encoder(OggOpusEnc *enc, enum finish_style style) {
  int guard = 0;
  while (guard++ < 100000) {
    int r = ope_encoder_drain_nonblocking(enc);
    if (r == OPE_OK) return 0;
    TASK_CHECK(r == OPE_WOULD_BLOCK);
    if (style == FINISH_WITH_RESUME) {
      int rr = ope_encoder_resume(enc);
      TASK_CHECK(rr == OPE_OK || rr == OPE_WOULD_BLOCK);
    }
  }
  return 1;
}

/* Feeds all PCM in bounded chunks; returns 1 if any assertion failed. The
   saw_partial_block flag records at least one WOULD_BLOCK that still accepted
   a non-empty prefix. */
static int feed_all(OggOpusEnc *enc, struct sink *s, const void *pcm, int frames,
    int channels, int is_float, int chunk, int use_resume, int *saw_partial_block) {
  int off = 0;
  int guard = 0;
  while (off < frames) {
    int take = chunk < frames - off ? chunk : frames - off;
    int used = -1;
    int r;
    sink_mark_call(s);
    if (is_float) {
      r = ope_encoder_write_float_some(enc, (const float *)pcm + (size_t)off*channels,
          take, &used);
    } else {
      r = ope_encoder_write_some(enc, (const opus_int16 *)pcm + (size_t)off*channels,
          take, &used);
    }
    TASK_CHECK(r == OPE_OK || r == OPE_WOULD_BLOCK);
    TASK_CHECK(used >= 0 && used <= take);
    if (r == OPE_WOULD_BLOCK) {
      /* Exactly one refusal ended the call: no busy retry of the same page. */
      TASK_CHECK(s->refusals_this_call == 1);
      if (used > 0) *saw_partial_block = 1;
      if (use_resume) {
        int rr;
        do {
          sink_mark_call(s);
          rr = ope_encoder_resume(enc);
          TASK_CHECK(rr == OPE_OK || rr == OPE_WOULD_BLOCK);
        } while (rr == OPE_WOULD_BLOCK);
      }
    }
    off += used;
    TASK_CHECK(guard++ < 1000000);
  }
  return 0;
}

static const struct enc_opts default_opts = {
  TEST_RATE, TEST_CHANNELS, 0, 0, -1, -1
};

/* Full run with scripted pauses, compared byte-for-byte with the reference. */
static int run_paused(const struct enc_opts *o, const opus_int16 *pcm16,
    const float *pcmf, int frames, int is_float, int chunk,
    const int *block_at, const int *budgets, int nblocks, enum finish_style style,
    struct sink *out, struct pkt_counter *pc) {
  struct sink s;
  OggOpusEnc *enc;
  int i;
  int partial = 0;
  sink_init(&s);
  for (i = 0; i < nblocks; i++) {
    s.block_at[i] = block_at[i];
    s.refuse_budget[i] = budgets[i];
  }
  s.block_n = nblocks;
  enc = make_nb_encoder(o, &s, pc, 1);
  TASK_CHECK(enc != NULL);
  TASK_CHECK(feed_all(enc, &s, is_float ? (const void *)pcmf : (const void *)pcm16,
      frames, o->channels, is_float, chunk, 1, &partial) == 0);
  TASK_CHECK(finish_encoder(enc, style) == 0);
  ope_encoder_destroy(enc);
  TASK_CHECK(s.closes == 1);
  *out = s;
  return 0;
}

static int outputs_equal(const struct sink *a, const struct sink *b) {
  return a->size == b->size && !memcmp(a->data, b->data, a->size);
}

/* Audible sample count implied by the final granule position. */
static uint64_t audible_samples(const struct sink *s, uint32_t *preskip_out) {
  struct page_info pages[64];
  int page_count = 0, packet_count = 0;
  uint32_t preskip = 0;
  TASK_CHECK(parse_pages(s->data, s->size, pages, 64, &page_count, &packet_count,
      &preskip) == 0);
  TASK_CHECK(page_count >= 2);
  TASK_CHECK((pages[page_count - 1].flags & 0x04) != 0);
  *preskip_out = preskip;
  return pages[page_count - 1].granule - preskip;
}

/* ======================================================================= */
/* consume group                                                           */
/* ======================================================================= */

static int case_consume_prefixes(void) {
  opus_int16 pcm[TEST_FRAMES*TEST_CHANNELS];
  struct sink ref;
  int chunks[] = { 1, 7, 113, 37, 256 };
  unsigned k;
  sink_init(&ref);
  make_pcm16(pcm, TEST_FRAMES, TEST_CHANNELS);
  TASK_CHECK(blocking_reference(&default_opts, pcm, TEST_FRAMES, &ref, NULL) == 0);
  for (k = 0; k < sizeof(chunks)/sizeof(chunks[0]); k++) {
    struct sink got;
    struct pkt_counter pc = { 0 };
    int block_at[2] = { 2, 5 };
    int budgets[2] = { 2, 1 };
    memset(&got, 0, sizeof(got));
    TASK_CHECK(run_paused(&default_opts, pcm, NULL, TEST_FRAMES, 0, chunks[k],
        block_at, budgets, 2, FINISH_WITH_RESUME, &got, &pc) == 0);
    TASK_CHECK(outputs_equal(&ref, &got));
    /* Header, tags and several audio packets, each notified exactly once. */
    TASK_CHECK(pc.packets >= 4);
    sink_free(&got);
  }
  sink_free(&ref);
  return 0;
}

static int case_consume_float_matches_int(void) {
  opus_int16 pcm16[TEST_FRAMES*TEST_CHANNELS];
  float pcmf[TEST_FRAMES*TEST_CHANNELS];
  struct sink ref, got_i, got_f;
  struct pkt_counter pci = { 0 }, pcf = { 0 };
  int block_at[1] = { 3 };
  int budgets[1] = { 3 };
  sink_init(&ref);
  sink_init(&got_i);
  sink_init(&got_f);
  make_pcm16(pcm16, TEST_FRAMES, TEST_CHANNELS);
  make_pcm_float(pcmf, pcm16, TEST_FRAMES*TEST_CHANNELS);
  TASK_CHECK(blocking_reference(&default_opts, pcm16, TEST_FRAMES, &ref, NULL) == 0);
  TASK_CHECK(run_paused(&default_opts, pcm16, NULL, TEST_FRAMES, 0, 113,
      block_at, budgets, 1, FINISH_WITH_REPEAT_DRAIN, &got_i, &pci) == 0);
  TASK_CHECK(run_paused(&default_opts, NULL, pcmf, TEST_FRAMES, 1, 113,
      block_at, budgets, 1, FINISH_WITH_RESUME, &got_f, &pcf) == 0);
  TASK_CHECK(outputs_equal(&ref, &got_i));
  TASK_CHECK(outputs_equal(&ref, &got_f));
  TASK_CHECK(pci.packets == pcf.packets && pci.packets >= 4);
  sink_free(&ref);
  sink_free(&got_i);
  sink_free(&got_f);
  return 0;
}

static int case_consume_zero_frame(void) {
  opus_int16 pcm[TEST_FRAMES*TEST_CHANNELS];
  struct sink s, ref;
  OggOpusEnc *enc;
  int used = -1;
  int r;
  sink_init(&s);
  sink_init(&ref);
  make_pcm16(pcm, TEST_FRAMES, TEST_CHANNELS);
  enc = make_nb_encoder(&default_opts, &s, NULL, 1);
  /* Zero-frame calls are legal with NULL PCM before any audio exists. */
  sink_mark_call(&s);
  r = ope_encoder_write_some(enc, NULL, 0, &used);
  TASK_CHECK(r == OPE_OK && used == 0);
  /* Feed a prefix, then let zero-frame calls advance the accepted audio. */
  r = ope_encoder_write_some(enc, pcm, 480, &used);
  TASK_CHECK(r == OPE_OK && used == 480);
  r = ope_encoder_write_some(enc, NULL, 0, &used);
  TASK_CHECK(r == OPE_OK && used == 0);
  r = ope_encoder_write_float_some(enc, NULL, 0, &used);
  TASK_CHECK(r == OPE_OK && used == 0);
  TASK_CHECK(finish_encoder(enc, FINISH_WITH_RESUME) == 0);
  ope_encoder_destroy(enc);
  TASK_CHECK(s.closes == 1);
  TASK_CHECK(blocking_reference(&default_opts, pcm, 480, &ref, NULL) == 0);
  TASK_CHECK(outputs_equal(&ref, &s));
  sink_free(&s);
  sink_free(&ref);
  return 0;
}

static int case_consume_bad_args(void) {
  opus_int16 pcm[64*TEST_CHANNELS];
  struct sink s, s2;
  OggOpusComments *comments;
  OggOpusEnc *enc, *pull, *file_enc;
  OpusEncCallbacks cb = { sink_write, sink_close };
  int err = 0;
  int used = 7;
  make_pcm16(pcm, 64, TEST_CHANNELS);
  sink_init(&s);
  enc = make_nb_encoder(&default_opts, &s, NULL, 1);

  /* Parameter errors must zero a valid consumed pointer and preserve state. */
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 10, NULL) == OPE_BAD_ARG);
  used = 7;
  TASK_CHECK(ope_encoder_write_some(enc, pcm, -1, &used) == OPE_BAD_ARG && used == 0);
  used = 7;
  TASK_CHECK(ope_encoder_write_some(enc, NULL, 5, &used) == OPE_BAD_ARG && used == 0);
  used = 7;
  TASK_CHECK(ope_encoder_write_float_some(enc, NULL, 1, &used) == OPE_BAD_ARG && used == 0);
  /* The encoder still works afterwards and completes a valid stream. */
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 64, &used) == OPE_OK && used == 64);
  TASK_CHECK(finish_encoder(enc, FINISH_WITH_RESUME) == 0);
  ope_encoder_destroy(enc);
  TASK_CHECK(s.closes == 1);
  sink_free(&s);

  /* enable() rejection matrix: object must remain usable in its old mode. */
  comments = ope_comments_create();
  sink_init(&s2);
  pull = ope_encoder_create_pull(comments, TEST_RATE, TEST_CHANNELS, 0, &err);
  TASK_CHECK(pull != NULL && err == OPE_OK);
  TASK_CHECK(ope_encoder_enable_nonblocking(pull) == OPE_BAD_ARG);
  ope_encoder_destroy(pull);

  sink_init(&s2);
  file_enc = ope_encoder_create_callbacks(&cb, &s2, comments, TEST_RATE, TEST_CHANNELS,
      255, &err);
  TASK_CHECK(file_enc != NULL && err == OPE_OK);
  TASK_CHECK(ope_encoder_enable_nonblocking(file_enc) == OPE_BAD_ARG);
  /* Family-255 encoder stays a working legacy callback encoder. */
  TASK_CHECK(ope_encoder_write(file_enc, pcm, 64) == OPE_OK);
  TASK_CHECK(ope_encoder_drain(file_enc) == OPE_OK);
  ope_encoder_destroy(file_enc);
  TASK_CHECK(s2.closes == 1);
  sink_free(&s2);

  sink_init(&s2);
  enc = make_nb_encoder(&default_opts, &s2, NULL, 1);
  TASK_CHECK(ope_encoder_enable_nonblocking(enc) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_enable_nonblocking(NULL) == OPE_BAD_ARG);
  ope_encoder_destroy(enc);
  sink_free(&s2);
  ope_comments_destroy(comments);
  return 0;
}

static int case_consume_drain_seals(void) {
  opus_int16 pcm[960*TEST_CHANNELS];
  struct sink s;
  OggOpusEnc *enc;
  int used = 0;
  sink_init(&s);
  make_pcm16(pcm, 960, TEST_CHANNELS);
  enc = make_nb_encoder(&default_opts, &s, NULL, 1);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 960, &used) == OPE_OK && used == 960);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  /* Input is sealed: non-empty PCM is rejected, zero-frame stays legal. */
  used = 9;
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 10, &used) == OPE_BAD_ARG && used == 0);
  used = 9;
  TASK_CHECK(ope_encoder_write_float_some(enc, (const float *)pcm, 4, &used) == OPE_BAD_ARG
      && used == 0);
  TASK_CHECK(ope_encoder_write_some(enc, NULL, 0, &used) == OPE_OK && used == 0);
  TASK_CHECK(ope_encoder_resume(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  ope_encoder_destroy(enc);
  TASK_CHECK(s.closes == 1);
  sink_free(&s);
  return 0;
}

/* ======================================================================= */
/* pages group                                                             */
/* ======================================================================= */

static int case_pages_identity(void) {
  opus_int16 pcm[TEST_FRAMES*TEST_CHANNELS];
  struct sink ref, got;
  struct page_info rp[64], gp[64];
  int rpages = 0, rpackets = 0, gpages = 0, gpackets = 0;
  uint32_t rpre = 0, gpre = 0;
  int pause_pos;
  sink_init(&ref);
  sink_init(&got);
  make_pcm16(pcm, TEST_FRAMES, TEST_CHANNELS);
  TASK_CHECK(blocking_reference(&default_opts, pcm, TEST_FRAMES, &ref, NULL) == 0);
  TASK_CHECK(parse_pages(ref.data, ref.size, rp, 64, &rpages, &rpackets, &rpre) == 0);
  TASK_CHECK(rpages >= 3);
  /* Pause in front of every real page position in turn. */
  for (pause_pos = 1; pause_pos <= rpages; pause_pos++) {
    int block_at[1] = { pause_pos };
    int budgets[1] = { 2 };
    memset(&got, 0, sizeof(got));
    TASK_CHECK(run_paused(&default_opts, pcm, NULL, TEST_FRAMES, 0, 113,
        block_at, budgets, 1,
        (pause_pos & 1) ? FINISH_WITH_RESUME : FINISH_WITH_REPEAT_DRAIN,
        &got, NULL) == 0);
    TASK_CHECK(outputs_equal(&ref, &got));
    TASK_CHECK(parse_pages(got.data, got.size, gp, 64, &gpages, &gpackets, &gpre) == 0);
    TASK_CHECK(gpages == rpages && gpackets == rpackets && gpre == rpre);
    {
      int i;
      for (i = 0; i < rpages; i++) {
        TASK_CHECK(gp[i].seq == rp[i].seq);
        TASK_CHECK(gp[i].crc == rp[i].crc);
        TASK_CHECK(gp[i].granule == rp[i].granule);
        TASK_CHECK(gp[i].flags == rp[i].flags);
      }
      TASK_CHECK((gp[gpages - 1].flags & 0x04) != 0);
      TASK_CHECK((gp[0].flags & 0x02) != 0);
    }
    sink_free(&got);
  }
  sink_free(&ref);
  return 0;
}

static int case_pages_retry_identical(void) {
  opus_int16 pcm[TEST_FRAMES*TEST_CHANNELS];
  struct sink s, ref;
  OggOpusEnc *enc;
  int block_at[3] = { 1, 2, 4 };
  int budgets[3] = { 4, 2, 3 };
  int i;
  sink_init(&s);
  sink_init(&ref);
  make_pcm16(pcm, TEST_FRAMES, TEST_CHANNELS);
  for (i = 0; i < 3; i++) {
    s.block_at[i] = block_at[i];
    s.refuse_budget[i] = budgets[i];
  }
  s.block_n = 3;
  enc = make_nb_encoder(&default_opts, &s, NULL, 1);
  TASK_CHECK(feed_all(enc, &s, pcm, TEST_FRAMES, TEST_CHANNELS, 0, 7, 0, NULL) == 0);
  /* No resume used: retries happen through fresh write/drain API calls. */
  TASK_CHECK(finish_encoder(enc, FINISH_WITH_REPEAT_DRAIN) == 0);
  ope_encoder_destroy(enc);
  TASK_CHECK(s.retries_checked >= 3);
  TASK_CHECK(s.retries_ok == s.retries_checked);
  TASK_CHECK(blocking_reference(&default_opts, pcm, TEST_FRAMES, &ref, NULL) == 0);
  TASK_CHECK(outputs_equal(&ref, &s));
  sink_free(&s);
  sink_free(&ref);
  return 0;
}

static int case_pages_consecutive_pauses(void) {
  opus_int16 pcm[TEST_FRAMES*TEST_CHANNELS];
  struct sink s, ref;
  OggOpusEnc *enc;
  int used = 0;
  int r;
  int guard = 0;
  sink_init(&s);
  sink_init(&ref);
  make_pcm16(pcm, TEST_FRAMES, TEST_CHANNELS);
  /* The queue stays closed for the first several delivery attempts. */
  s.block_at[0] = 1;
  s.refuse_budget[0] = 6;
  s.block_n = 1;
  enc = make_nb_encoder(&default_opts, &s, NULL, 1);
  r = ope_encoder_write_some(enc, pcm, TEST_FRAMES, &used);
  TASK_CHECK(r == OPE_WOULD_BLOCK);
  TASK_CHECK(used >= 0);
  /* Repeated resumes while the queue remains full; each is an immediate retry. */
  while (guard++ < 8) {
    sink_mark_call(&s);
    r = ope_encoder_resume(enc);
    TASK_CHECK(r == OPE_OK || r == OPE_WOULD_BLOCK);
    if (r == OPE_WOULD_BLOCK) TASK_CHECK(s.refusals_this_call == 1);
    if (r == OPE_OK) break;
  }
  TASK_CHECK(r == OPE_OK);
  {
    int off = used;
    TASK_CHECK(feed_all(enc, &s, pcm + (size_t)off*TEST_CHANNELS, TEST_FRAMES - off,
        TEST_CHANNELS, 0, 113, 1, NULL) == 0);
  }
  TASK_CHECK(finish_encoder(enc, FINISH_WITH_RESUME) == 0);
  ope_encoder_destroy(enc);
  TASK_CHECK(s.closes == 1);
  TASK_CHECK(blocking_reference(&default_opts, pcm, TEST_FRAMES, &ref, NULL) == 0);
  TASK_CHECK(outputs_equal(&ref, &s));
  sink_free(&s);
  sink_free(&ref);
  return 0;
}

static int case_pages_packet_notifications(void) {
  opus_int16 pcm[TEST_FRAMES*TEST_CHANNELS];
  struct sink ref_s, got_s;
  struct pkt_counter ref_pc = { 0 }, got_pc = { 0 };
  struct page_info pages[64];
  int page_count = 0, packet_count = 0;
  uint32_t preskip = 0;
  int block_at[2] = { 2, 6 };
  int budgets[2] = { 2, 2 };
  sink_init(&ref_s);
  sink_init(&got_s);
  make_pcm16(pcm, TEST_FRAMES, TEST_CHANNELS);
  TASK_CHECK(blocking_reference(&default_opts, pcm, TEST_FRAMES, &ref_s, &ref_pc) == 0);
  TASK_CHECK(run_paused(&default_opts, pcm, NULL, TEST_FRAMES, 0, 113,
      block_at, budgets, 2, FINISH_WITH_RESUME, &got_s, &got_pc) == 0);
  TASK_CHECK(got_pc.packets == ref_pc.packets);
  TASK_CHECK(parse_pages(got_s.data, got_s.size, pages, 64, &page_count, &packet_count,
      &preskip) == 0);
  /* Packet callback fires once per Ogg packet. */
  TASK_CHECK(packet_count == got_pc.packets);
  TASK_CHECK(packet_count >= 4);
  TASK_CHECK(outputs_equal(&ref_s, &got_s));
  sink_free(&ref_s);
  sink_free(&got_s);
  return 0;
}

static int case_pages_interleaved(void) {
  opus_int16 pcm_a[2000*TEST_CHANNELS];
  opus_int16 pcm_b[1500*TEST_CHANNELS];
  struct sink sa, sb, ref_a, ref_b;
  OggOpusEnc *a, *b;
  int ua = 0, ub = 0, guard = 0;
  sink_init(&sa);
  sink_init(&sb);
  sink_init(&ref_a);
  sink_init(&ref_b);
  make_pcm16(pcm_a, 2000, TEST_CHANNELS);
  make_pcm16(pcm_b, 1500, TEST_CHANNELS);
  /* A blocks on its second page, B must keep making progress independently. */
  sa.block_at[0] = 2;
  sa.refuse_budget[0] = 3;
  sa.block_n = 1;
  a = make_nb_encoder(&default_opts, &sa, NULL, 1);
  b = make_nb_encoder(&default_opts, &sb, NULL, 1);
  while ((ua < 2000 || ub < 1500) && guard++ < 1000000) {
    if (ua < 2000) {
      int r = ope_encoder_write_some(a, pcm_a + (size_t)ua*TEST_CHANNELS, 2000 - ua, &ua);
      TASK_CHECK(r == OPE_OK || r == OPE_WOULD_BLOCK);
    }
    if (ub < 1500) {
      int r = ope_encoder_write_some(b, pcm_b + (size_t)ub*TEST_CHANNELS, 1500 - ub, &ub);
      TASK_CHECK(r == OPE_OK || r == OPE_WOULD_BLOCK);
      if (r == OPE_WOULD_BLOCK) TASK_CHECK(ope_encoder_resume(b) >= 0);
    }
    if (ua < 2000) {
      int r = ope_encoder_resume(a);
      TASK_CHECK(r == OPE_OK || r == OPE_WOULD_BLOCK);
    }
  }
  TASK_CHECK(ua == 2000 && ub == 1500);
  TASK_CHECK(finish_encoder(a, FINISH_WITH_RESUME) == 0);
  TASK_CHECK(finish_encoder(b, FINISH_WITH_REPEAT_DRAIN) == 0);
  ope_encoder_destroy(a);
  ope_encoder_destroy(b);
  TASK_CHECK(sa.closes == 1 && sb.closes == 1);
  TASK_CHECK(blocking_reference(&default_opts, pcm_a, 2000, &ref_a, NULL) == 0);
  TASK_CHECK(blocking_reference(&default_opts, pcm_b, 1500, &ref_b, NULL) == 0);
  TASK_CHECK(outputs_equal(&ref_a, &sa));
  TASK_CHECK(outputs_equal(&ref_b, &sb));
  sink_free(&sa);
  sink_free(&sb);
  sink_free(&ref_a);
  sink_free(&ref_b);
  return 0;
}

static int case_pages_permanent_fail(void) {
  opus_int16 pcm[TEST_FRAMES*TEST_CHANNELS];
  struct sink s;
  OggOpusEnc *enc;
  int used = 0;
  int r1, r2, r3, writes;
  sink_init(&s);
  make_pcm16(pcm, TEST_FRAMES, TEST_CHANNELS);
  s.fail_at = 2;
  enc = make_nb_encoder(&default_opts, &s, NULL, 1);
  r1 = ope_encoder_write_some(enc, pcm, TEST_FRAMES, &used);
  TASK_CHECK(r1 == OPE_WRITE_FAIL);
  writes = s.write_calls;
  /* Sticky: no further write callbacks, every entry reports the failure. */
  r2 = ope_encoder_resume(enc);
  r3 = ope_encoder_drain_nonblocking(enc);
  TASK_CHECK(r2 == OPE_WRITE_FAIL && r3 == OPE_WRITE_FAIL);
  TASK_CHECK(s.write_calls == writes);
  TASK_CHECK(s.closes == 0);
  /* destroy releases everything, including the unacknowledged page. */
  ope_encoder_destroy(enc);
  TASK_CHECK(s.closes == 0);
  sink_free(&s);
  return 0;
}

/* ======================================================================= */
/* finish group                                                            */
/* ======================================================================= */

static int case_finish_pauses_everywhere(void) {
  opus_int16 pcm[TEST_FRAMES*TEST_CHANNELS];
  struct sink ref, got;
  struct page_info pages[64];
  int page_count = 0, packet_count = 0;
  uint32_t preskip = 0;
  uint64_t audible;
  int pause_pos;
  struct enc_opts o = { TEST_RATE, TEST_CHANNELS, 0, OPUS_FRAMESIZE_60_MS, 48000, 24000 };
  sink_init(&ref);
  sink_init(&got);
  make_pcm16(pcm, TEST_FRAMES, TEST_CHANNELS);
  TASK_CHECK(blocking_reference(&o, pcm, TEST_FRAMES, &ref, NULL) == 0);
  TASK_CHECK(parse_pages(ref.data, ref.size, pages, 64, &page_count, &packet_count,
      &preskip) == 0);
  for (pause_pos = 1; pause_pos <= page_count; pause_pos++) {
    int block_at[1] = { pause_pos };
    int budgets[1] = { 3 };
    memset(&got, 0, sizeof(got));
    TASK_CHECK(run_paused(&o, pcm, NULL, TEST_FRAMES, 0, 113, block_at, budgets, 1,
        FINISH_WITH_RESUME, &got, NULL) == 0);
    TASK_CHECK(outputs_equal(&ref, &got));
    audible = audible_samples(&got, &preskip);
    TASK_CHECK(audible == (uint64_t)((TEST_FRAMES*TEST_RATE_OUT + TEST_RATE - 1)/TEST_RATE));
    TASK_CHECK(got.closes == 1);
    sink_free(&got);
  }
  sink_free(&ref);
  return 0;
}

static int case_finish_idempotent(void) {
  opus_int16 pcm[1920*TEST_CHANNELS];
  struct sink s;
  OggOpusEnc *enc;
  int used = 0;
  sink_init(&s);
  make_pcm16(pcm, 1920, TEST_CHANNELS);
  enc = make_nb_encoder(&default_opts, &s, NULL, 1);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 1920, &used) == OPE_OK && used == 1920);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_resume(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_OK);
  ope_encoder_destroy(enc);
  TASK_CHECK(s.closes == 1);
  sink_free(&s);
  return 0;
}

static int case_finish_zero_and_short(void) {
  const int lengths[3] = { 0, 1, 37 };
  unsigned k;
  for (k = 0; k < sizeof(lengths)/sizeof(lengths[0]); k++) {
    int n = lengths[k];
    opus_int16 *pcm = calloc((size_t)(n ? n : 1)*TEST_CHANNELS, sizeof(opus_int16));
    float *pcmf = calloc((size_t)(n ? n : 1)*TEST_CHANNELS, sizeof(float));
    struct sink ref, got;
    uint32_t preskip = 0;
    uint64_t audible;
    int block_at[1] = { 1 };
    int budgets[1] = { 2 };
    TASK_CHECK(pcm != NULL && pcmf != NULL);
    make_pcm16(pcm, n ? n : 1, TEST_CHANNELS);
    make_pcm_float(pcmf, pcm, (n ? n : 1)*TEST_CHANNELS);
    sink_init(&ref);
    sink_init(&got);
    TASK_CHECK(blocking_reference(&default_opts, pcm, n, &ref, NULL) == 0);
    TASK_CHECK(run_paused(&default_opts, pcm, pcmf, n, 1, 7, block_at, budgets, 1,
        FINISH_WITH_RESUME, &got, NULL) == 0);
    TASK_CHECK(outputs_equal(&ref, &got));
    audible = audible_samples(&got, &preskip);
    TASK_CHECK(audible == (uint64_t)((n*TEST_RATE_OUT + TEST_RATE - 1)/TEST_RATE));
    TASK_CHECK(got.closes == 1);
    sink_free(&ref);
    sink_free(&got);
    free(pcm);
    free(pcmf);
  }
  return 0;
}

static int case_finish_close_fail(void) {
  opus_int16 pcm[960*TEST_CHANNELS];
  struct sink s;
  OggOpusEnc *enc;
  int used = 0;
  sink_init(&s);
  s.close_fail = 1;
  make_pcm16(pcm, 960, TEST_CHANNELS);
  enc = make_nb_encoder(&default_opts, &s, NULL, 1);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 960, &used) == OPE_OK);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_CLOSE_FAIL);
  TASK_CHECK(ope_encoder_drain_nonblocking(enc) == OPE_CLOSE_FAIL);
  TASK_CHECK(ope_encoder_resume(enc) == OPE_CLOSE_FAIL);
  ope_encoder_destroy(enc);
  /* close ran exactly once; destroy must not invoke it again. */
  TASK_CHECK(s.closes == 1);
  sink_free(&s);
  return 0;
}

static int case_finish_resume_not_sealing(void) {
  opus_int16 pcm[2000*TEST_CHANNELS];
  struct sink s;
  OggOpusEnc *enc;
  int used = 0;
  sink_init(&s);
  make_pcm16(pcm, 2000, TEST_CHANNELS);
  enc = make_nb_encoder(&default_opts, &s, NULL, 1);
  TASK_CHECK(ope_encoder_resume(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_write_some(enc, pcm, 1000, &used) == OPE_OK && used == 1000);
  TASK_CHECK(ope_encoder_resume(enc) == OPE_OK);
  TASK_CHECK(ope_encoder_write_some(enc, pcm + 1000*TEST_CHANNELS, 1000, &used) == OPE_OK
      && used == 1000);
  TASK_CHECK(finish_encoder(enc, FINISH_WITH_RESUME) == 0);
  ope_encoder_destroy(enc);
  TASK_CHECK(s.closes == 1);
  sink_free(&s);
  return 0;
}

static int case_finish_legacy_semantics(void) {
  opus_int16 pcm[1920*TEST_CHANNELS];
  struct sink s;
  OpusEncCallbacks cb = { sink_write, sink_close };
  OggOpusComments *comments;
  OggOpusEnc *legacy, *pull;
  OggOpusEnc *nb;
  unsigned char *page = NULL;
  opus_int32 page_len = 0;
  int err = 0;
  int used = 0;
  sink_init(&s);
  make_pcm16(pcm, 1920, TEST_CHANNELS);

  /* Plain callback encoder keeps its old blocking semantics. */
  comments = ope_comments_create();
  legacy = ope_encoder_create_callbacks(&cb, &s, comments, TEST_RATE, TEST_CHANNELS, 0, &err);
  TASK_CHECK(legacy != NULL && err == OPE_OK);
  TASK_CHECK(ope_encoder_write(legacy, pcm, 1920) == OPE_OK);
  TASK_CHECK(ope_encoder_drain(legacy) == OPE_OK);
  TASK_CHECK(ope_encoder_write(legacy, pcm, 10) == OPE_TOO_LATE);
  TASK_CHECK(ope_encoder_get_page(legacy, &page, &page_len, 1) == 0);
  TASK_CHECK(ope_encoder_write_some(legacy, pcm, 10, &used) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_resume(legacy) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_drain_nonblocking(legacy) == OPE_BAD_ARG);
  ope_encoder_destroy(legacy);
  TASK_CHECK(s.closes == 1);
  sink_free(&s);

  /* Pull encoder: non-blocking rejected, pull API still available. */
  pull = ope_encoder_create_pull(comments, TEST_RATE, TEST_CHANNELS, 0, &err);
  TASK_CHECK(pull != NULL && err == OPE_OK);
  TASK_CHECK(ope_encoder_enable_nonblocking(pull) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_write(pull, pcm, 960) == OPE_OK);
  TASK_CHECK(ope_encoder_get_page(pull, &page, &page_len, 1) == 1);
  TASK_CHECK(page_len > 0);
  ope_encoder_destroy(pull);

  /* A non-blocking encoder rejects the blocking pull/flush entries. */
  sink_init(&s);
  nb = make_nb_encoder(&default_opts, &s, NULL, 1);
  TASK_CHECK(ope_encoder_chain_current(nb, comments) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_continue_new_callbacks(nb, &s, comments) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_flush_header(nb) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_get_page(nb, &page, &page_len, 0) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_write(nb, pcm, 10) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_drain(nb) == OPE_BAD_ARG);
  TASK_CHECK(ope_encoder_write_some(nb, pcm, 10, &used) == OPE_OK && used == 10);
  TASK_CHECK(finish_encoder(nb, FINISH_WITH_RESUME) == 0);
  ope_encoder_destroy(nb);
  TASK_CHECK(s.closes == 1);
  sink_free(&s);
  ope_comments_destroy(comments);
  return 0;
}

/* ----------------------------------------------------------------------- */
/* Registration                                                            */
/* ----------------------------------------------------------------------- */

const struct task_case task_cases[] = {
  { "consume", "prefixes",            case_consume_prefixes },
  { "consume", "float_matches_int",   case_consume_float_matches_int },
  { "consume", "zero_frame",          case_consume_zero_frame },
  { "consume", "bad_args",            case_consume_bad_args },
  { "consume", "drain_seals",         case_consume_drain_seals },

  { "pages",   "identity",            case_pages_identity },
  { "pages",   "retry_identical",     case_pages_retry_identical },
  { "pages",   "consecutive_pauses",  case_pages_consecutive_pauses },
  { "pages",   "packet_notifications", case_pages_packet_notifications },
  { "pages",   "interleaved",         case_pages_interleaved },
  { "pages",   "permanent_fail",      case_pages_permanent_fail },

  { "finish",  "pauses_everywhere",   case_finish_pauses_everywhere },
  { "finish",  "idempotent",          case_finish_idempotent },
  { "finish",  "zero_and_short",      case_finish_zero_and_short },
  { "finish",  "close_fail",          case_finish_close_fail },
  { "finish",  "resume_not_sealing",  case_finish_resume_not_sealing },
  { "finish",  "legacy_semantics",    case_finish_legacy_semantics },
};

const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
