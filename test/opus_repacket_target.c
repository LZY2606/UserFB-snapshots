/*
 * Copyright © 2026 Mozilla Foundation
 *
 * This program is made available under an ISC-style license.  See the
 * accompanying file LICENSE for details.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "task_support/check.h"
#include "task_support/webm_fixture.h"

#include "nestegg/nestegg_opus.h"

#define ID_INFO            0x1549a966U
#define ID_TIMECODE_SCALE  0x2ad7b1U

int task_api_contract(nestegg * ctx);

/* ------------------------------------------------------------------ */
/* Deterministic frame bodies: byte i of frame tag is derived from both */
/* so output frames can be matched back to their source frame.          */

static unsigned char
body_byte(unsigned int tag, size_t i)
{
  return (unsigned char) (tag * 31u + (unsigned int) i * 7u + 1u);
}

static void
fill_body(unsigned char * out, unsigned int tag, size_t len)
{
  size_t i;
  for (i = 0; i < len; ++i)
    out[i] = body_byte(tag, i);
}

/* ------------------------------------------------------------------ */
/* WebM fixture construction.                                           */

struct test_lace {
  const unsigned char * data;
  size_t len;
};

static void
put_info(struct buffer * segment, uint64_t scale)
{
  struct buffer info = { 0 };
  buffer_put_uint(&info, ID_TIMECODE_SCALE, scale);
  buffer_put_master(segment, ID_INFO, &info);
  buffer_destroy(&info);
}

static void
put_opus_tracks(struct buffer * out, unsigned int channels, uint64_t codec_delay)
{
  struct buffer tracks = { 0 }, audio = { 0 }, params = { 0 };
  unsigned char head[19];
  const unsigned char rate[] = { 0x47, 0x3b, 0x80, 0 };

  memcpy(head, "OpusHead", 8);
  head[8] = 1;                          /* version */
  head[9] = (unsigned char) channels;
  head[10] = 56; head[11] = 1;          /* pre-skip 312 */
  head[12] = 128; head[13] = 187;       /* 48000 Hz LE */
  head[14] = 0; head[15] = 0;
  head[16] = 0; head[17] = 0;           /* gain */
  head[18] = 0;                         /* mapping family 0 */

  put_track_entry(&tracks, 1);          /* zero-based track 0: video */
  buffer_put_uint(&audio, ID_TRACK_NUMBER, 2);
  buffer_put_uint(&audio, ID_TRACK_UID, 22);
  buffer_put_uint(&audio, ID_TRACK_TYPE, 2);
  buffer_put_string(&audio, ID_CODEC_ID, "A_OPUS");
  put_binary(&audio, 0x63a2, head, sizeof head);
  buffer_put_uint(&audio, 0x56aa, codec_delay);
  buffer_put_uint(&audio, 0x56bb, 80000000);
  buffer_put_uint(&params, 0x9f, channels);
  put_binary(&params, 0xb5, rate, sizeof rate);
  buffer_put_master(&audio, 0xe1, &params);
  buffer_put_master(&tracks, ID_TRACK_ENTRY, &audio);
  buffer_put_master(out, ID_TRACKS, &tracks);
  buffer_destroy(&tracks);
  buffer_destroy(&audio);
  buffer_destroy(&params);
}

static void
put_svint(struct buffer * out, int64_t value)
{
  unsigned int width;
  int64_t bias = 0;
  for (width = 1; width <= 8; ++width) {
    bias = (INT64_C(1) << (7 * width - 1)) - 1;
    if (value >= -bias && value <= bias)
      break;
  }
  buffer_put_vint(out, (uint64_t) (value + bias));
}

/* lacing: 0 none, 1 xiph, 2 fixed, 3 ebml */
static void
put_block_payload(struct buffer * block, uint64_t track, int timecode,
                  unsigned char flags_extra, int lacing,
                  const struct test_lace * laces, unsigned int n)
{
  unsigned int i;
  buffer_put_vint(block, track);
  buffer_put_byte(block, (unsigned char) ((timecode >> 8) & 0xff));
  buffer_put_byte(block, (unsigned char) (timecode & 0xff));
  buffer_put_byte(block, (unsigned char) (flags_extra | (lacing << 1)));
  if (lacing) {
    buffer_put_byte(block, (unsigned char) (n - 1));
    if (lacing == 1) {
      for (i = 0; i + 1 < n; ++i) {
        size_t s = laces[i].len;
        while (s >= 255) {
          buffer_put_byte(block, 255);
          s -= 255;
        }
        buffer_put_byte(block, (unsigned char) s);
      }
    } else if (lacing == 3) {
      buffer_put_vint(block, laces[0].len);
      for (i = 1; i + 1 < n; ++i)
        put_svint(block, (int64_t) laces[i].len - (int64_t) laces[i - 1].len);
    }
  }
  for (i = 0; i < n; ++i)
    buffer_put(block, laces[i].data, laces[i].len);
}

struct tfile {
  struct buffer file;
  struct buffer segment;
  struct buffer cluster;
  int cluster_open;
};

static void
tf_begin(struct tfile * t, unsigned int channels, uint64_t codec_delay,
         uint64_t timecode_scale)
{
  struct buffer tracks = { 0 };
  memset(t, 0, sizeof(*t));
  if (timecode_scale)
    put_info(&t->segment, timecode_scale);
  put_opus_tracks(&tracks, channels, codec_delay);
  buffer_put(&t->segment, tracks.data, tracks.length);
  buffer_destroy(&tracks);
}

static void
tf_cluster(struct tfile * t, uint64_t timecode)
{
  if (t->cluster_open) {
    buffer_put_master(&t->segment, ID_CLUSTER, &t->cluster);
    buffer_clear(&t->cluster);
  }
  buffer_put_uint(&t->cluster, ID_TIMECODE, timecode);
  t->cluster_open = 1;
}

static void
tf_simple(struct tfile * t, uint64_t track, int timecode, int lacing,
          const struct test_lace * laces, unsigned int n)
{
  struct buffer block = { 0 };
  put_block_payload(&block, track, timecode, 0x80, lacing, laces, n);
  put_binary(&t->cluster, ID_SIMPLE_BLOCK, block.data, block.length);
  buffer_destroy(&block);
}

static void
tf_group(struct tfile * t, uint64_t track, int timecode, int lacing,
         const struct test_lace * laces, unsigned int n, int has_padding,
         int64_t padding_ns)
{
  struct buffer group = { 0 }, block = { 0 };
  put_block_payload(&block, track, timecode, 0, lacing, laces, n);
  put_binary(&group, 0xa1, block.data, block.length);
  if (has_padding) {
    unsigned char bytes[8];
    uint64_t bits = (uint64_t) padding_ns;
    unsigned int i;
    for (i = 0; i < 8; ++i)
      bytes[7 - i] = (unsigned char) (bits >> (i * 8));
    put_binary(&group, 0x75a2, bytes, 8);
  }
  buffer_put_master(&t->cluster, 0xa0, &group);
  buffer_destroy(&group);
  buffer_destroy(&block);
}

static void
tf_done(struct tfile * t)
{
  if (t->cluster_open) {
    buffer_put_master(&t->segment, ID_CLUSTER, &t->cluster);
    buffer_clear(&t->cluster);
  }
  put_ebml_header(&t->file);
  buffer_put_master(&t->file, ID_SEGMENT, &t->segment);
  buffer_destroy(&t->segment);
  buffer_destroy(&t->cluster);
}

static void
tf_destroy(struct tfile * t)
{
  buffer_destroy(&t->file);
}

/* ------------------------------------------------------------------ */
/* Source Opus packet builders.                                         */

static size_t
src_code0(unsigned char * out, unsigned char toc, unsigned int tag, size_t len)
{
  out[0] = toc;
  fill_body(out + 1, tag, len);
  return 1 + len;
}

static size_t
src_code2(unsigned char * out, unsigned char toc, unsigned int tag1,
          size_t len1, unsigned int tag2, size_t len2)
{
  size_t pos = 0;
  out[pos++] = toc;
  if (len1 < 252) {
    out[pos++] = (unsigned char) len1;
  } else {
    out[pos] = (unsigned char) (252 + (len1 & 3));
    out[pos + 1] = (unsigned char) ((len1 - out[pos]) / 4);
    pos += 2;
  }
  fill_body(out + pos, tag1, len1);
  pos += len1;
  fill_body(out + pos, tag2, len2);
  pos += len2;
  return pos;
}

/* ------------------------------------------------------------------ */
/* Independent output packet reader (test oracle).                      */

struct oframe {
  const unsigned char * data;
  size_t len;
};

static uint32_t
o_toc_samples(unsigned char toc)
{
  static const uint32_t table[32] = {
    480, 960, 1920, 2880, 480, 960, 1920, 2880,
    480, 960, 1920, 2880, 480, 960, 480, 960,
    120, 240, 480, 960, 120, 240, 480, 960,
    120, 240, 480, 960, 120, 240, 480, 960
  };
  return table[toc >> 3];
}

static int
o_len(const unsigned char * p, size_t n, uint32_t * value, size_t * used)
{
  if (n < 1)
    return -1;
  if (p[0] < 252) {
    *value = p[0];
    *used = 1;
    return 0;
  }
  if (n < 2)
    return -1;
  *value = 4u * p[1] + p[0];
  *used = 2;
  return 0;
}

/* Returns the frame count, or 0 for a structurally invalid packet. */
static unsigned int
o_parse(const unsigned char * p, size_t n, unsigned char * toc_out,
        struct oframe * frames, uint32_t * samples_out)
{
  unsigned char toc;
  unsigned int code, count, i;
  uint32_t samples;
  size_t pos, end;

  if (!p || n < 1)
    return 0;
  toc = p[0];
  code = toc & 3;
  samples = o_toc_samples(toc);
  pos = 1;
  end = n;
  count = 0;

  if (code == 0) {
    count = 1;
    frames[0].data = p + 1;
    frames[0].len = end - 1;
  } else if (code == 1) {
    if ((end - 1) & 1)
      return 0;
    count = 2;
    frames[0].data = p + 1;
    frames[0].len = (end - 1) / 2;
    frames[1].data = p + 1 + frames[0].len;
    frames[1].len = frames[0].len;
  } else if (code == 2) {
    uint32_t first;
    size_t used;
    if (o_len(p + pos, end - pos, &first, &used) != 0)
      return 0;
    pos += used;
    if (first > end - pos)
      return 0;
    count = 2;
    frames[0].data = p + pos;
    frames[0].len = first;
    frames[1].data = p + pos + first;
    frames[1].len = end - pos - first;
  } else {
    unsigned char ch;
    int vbr, padded;
    size_t padding = 0;
    if (end - pos < 1)
      return 0;
    ch = p[pos++];
    vbr = ch & 0x80;
    padded = ch & 0x40;
    count = ch & 0x3f;
    if (count < 1 || count > 48)
      return 0;
    if (padded) {
      unsigned int b;
      do {
        if (end - pos < 1)
          return 0;
        b = p[pos++];
        padding += b == 255 ? 254 : b;
      } while (b == 255);
      if (padding > end - pos)
        return 0;
      end -= padding;
    }
    if (vbr) {
      size_t total = 0, off;
      for (i = 0; i + 1 < count; ++i) {
        uint32_t l;
        size_t used;
        if (o_len(p + pos, end - pos, &l, &used) != 0)
          return 0;
        pos += used;
        frames[i].len = l;
        total += l;
        if (total > end - pos)
          return 0;
      }
      frames[count - 1].len = end - pos - total;
      off = pos;
      for (i = 0; i < count; ++i) {
        frames[i].data = p + off;
        off += frames[i].len;
      }
    } else {
      size_t body = end - pos;
      if (body % count)
        return 0;
      for (i = 0; i < count; ++i) {
        frames[i].len = body / count;
        frames[i].data = p + pos + i * frames[i].len;
      }
    }
  }

  for (i = 0; i < count; ++i)
    if (frames[i].len > 1275)
      return 0;
  if ((uint64_t) count * samples > 5760)
    return 0;

  *toc_out = toc;
  *samples_out = samples * count;
  return count;
}

/* ------------------------------------------------------------------ */
/* Expectation helpers.                                                 */

struct expect_frame {
  unsigned int tag;
  size_t len;
};

static int
check_packet(const nestegg_opus_packet * p, unsigned char toc, int64_t base_ns,
             uint64_t offset_samples, uint32_t decoded, uint32_t trim_start,
             uint32_t trim_end, const struct expect_frame * ef,
             unsigned int nframes)
{
  unsigned char ptoc = 0;
  struct oframe frames[64];
  uint32_t total = 0;
  unsigned int got, i;
  size_t j;

  TASK_CHECK(p != NULL);
  TASK_CHECK(p->base_ns == base_ns);
  TASK_CHECK(p->offset_samples == offset_samples);
  TASK_CHECK(p->decoded_samples == decoded);
  TASK_CHECK(p->trim_start == trim_start);
  TASK_CHECK(p->trim_end == trim_end);
  got = o_parse(p->data, p->length, &ptoc, frames, &total);
  TASK_CHECK(got == nframes);
  TASK_CHECK(ptoc == toc);
  TASK_CHECK(total == decoded);
  for (i = 0; i < got && i < nframes; ++i) {
    TASK_CHECK(frames[i].len == ef[i].len);
    if (frames[i].len == ef[i].len)
      for (j = 0; j < frames[i].len; ++j)
        TASK_CHECK(frames[i].data[j] == body_byte(ef[i].tag, j));
  }
  return 0;
}

static int
step(nestegg_opus_reader * r, nestegg_opus_packet ** p)
{
  int rc = nestegg_opus_reader_next(r, p);
  TASK_CHECK(rc == 1);
  TASK_CHECK(*p != NULL);
  return 0;
}

static int
expect_eof(nestegg_opus_reader * r)
{
  nestegg_opus_packet * p = (nestegg_opus_packet *) (uintptr_t) 1;
  int rc = nestegg_opus_reader_next(r, &p);
  TASK_CHECK(rc == 0);
  TASK_CHECK(p == NULL);
  return 0;
}

static int
expect_error(nestegg_opus_reader * r)
{
  nestegg_opus_packet * p = (nestegg_opus_packet *) (uintptr_t) 1;
  int rc = nestegg_opus_reader_next(r, &p);
  TASK_CHECK(rc == -1);
  TASK_CHECK(p == NULL);
  return 0;
}

/* ------------------------------------------------------------------ */
/* framing group                                                        */

/* Single-frame packets: one code 0 frame per output, cross-block. */
static int
case_framing_code0(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char a[8], b[8], c[8];
  struct test_lace lace;
  struct expect_frame ef[1];

  tf_begin(&t, 2, 6500000, 0);
  tf_cluster(&t, 0);
  lace.len = src_code0(a, 0x98, 1, 3); lace.data = a;
  tf_simple(&t, 2, 0, 0, &lace, 1);
  lace.len = src_code0(b, 0x98, 2, 4); lace.data = b;
  tf_simple(&t, 2, 20, 0, &lace, 1);
  lace.len = src_code0(c, 0x98, 3, 2); lace.data = c;
  tf_simple(&t, 2, 40, 0, &lace, 1);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 960) == 0);

  ef[0].tag = 1; ef[0].len = 3;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 4 && p->data[0] == 0x98);
  TASK_CHECK(check_packet(p, 0x98, -6500000, 0, 960, 0, 0, ef, 1) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 2; ef[0].len = 4;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 5 && p->data[0] == 0x98);
  TASK_CHECK(check_packet(p, 0x98, 13500000, 0, 960, 0, 0, ef, 1) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 3; ef[0].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 3 && p->data[0] == 0x98);
  TASK_CHECK(check_packet(p, 0x98, 33500000, 0, 960, 0, 0, ef, 1) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);
  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* Two equal-length frames merge into a code 1 packet. */
static int
case_framing_code1(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char src[4][4];
  struct test_lace lace;
  struct expect_frame ef[2];
  int k;

  tf_begin(&t, 1, 0, 0);
  tf_cluster(&t, 0);
  for (k = 0; k < 4; ++k) {
    lace.len = src_code0(src[k], 0x90, (unsigned int) (k + 1), 3);
    lace.data = src[k];
    tf_simple(&t, 2, k * 10, 0, &lace, 1);
  }
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 960) == 0);

  ef[0].tag = 1; ef[0].len = 3;
  ef[1].tag = 2; ef[1].len = 3;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 7 && p->data[0] == 0x91);
  TASK_CHECK(check_packet(p, 0x91, 0, 0, 960, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 3; ef[0].len = 3;
  ef[1].tag = 4; ef[1].len = 3;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 7 && p->data[0] == 0x91);
  TASK_CHECK(check_packet(p, 0x91, 20000000, 0, 960, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* Two variable-length frames: code 2 output, lengths crossing 251 bytes
   in both directions (input parse and output encode). */
static int
case_framing_code2(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  static unsigned char a[301], b[6], c[308], d[4];
  struct test_lace lace;
  struct expect_frame ef[2];

  tf_begin(&t, 2, 0, 0);
  tf_cluster(&t, 0);
  lace.len = src_code0(a, 0x90, 1, 300); lace.data = a;
  tf_simple(&t, 2, 0, 0, &lace, 1);
  lace.len = src_code0(b, 0x90, 2, 5); lace.data = b;
  tf_simple(&t, 2, 10, 0, &lace, 1);
  /* A source code 2 packet whose first frame needs a two-byte length. */
  lace.len = src_code2(c, 0x92, 3, 300, 4, 5); lace.data = c;
  tf_simple(&t, 2, 20, 0, &lace, 1);
  lace.len = src_code0(d, 0x90, 5, 3); lace.data = d;
  tf_simple(&t, 2, 40, 0, &lace, 1);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 960) == 0);

  ef[0].tag = 1; ef[0].len = 300;
  ef[1].tag = 2; ef[1].len = 5;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 308);
  TASK_CHECK(p->data[0] == 0x92 && p->data[1] == 252 && p->data[2] == 12);
  TASK_CHECK(check_packet(p, 0x92, 0, 0, 960, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 3; ef[0].len = 300;
  ef[1].tag = 4; ef[1].len = 5;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 308);
  TASK_CHECK(p->data[0] == 0x92 && p->data[1] == 252 && p->data[2] == 12);
  TASK_CHECK(check_packet(p, 0x92, 20000000, 0, 960, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 5; ef[0].len = 3;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 4 && p->data[0] == 0x90);
  TASK_CHECK(check_packet(p, 0x90, 40000000, 0, 480, 0, 0, ef, 1) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* More than two frames: code 3 CBR for equal lengths, VBR otherwise. */
static int
case_framing_code3(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char src[4][6];
  struct test_lace lace;
  struct expect_frame ef[4];
  static const size_t lens[4] = { 1, 2, 3, 5 };
  int k;

  tf_begin(&t, 1, 0, 0);
  tf_cluster(&t, 0);
  for (k = 0; k < 4; ++k) {
    lace.len = src_code0(src[k], 0x90, (unsigned int) (k + 1), 2);
    lace.data = src[k];
    tf_simple(&t, 2, k * 10, 0, &lace, 1);
  }
  for (k = 0; k < 4; ++k) {
    lace.len = src_code0(src[k], 0x90, (unsigned int) (k + 5), lens[k]);
    lace.data = src[k];
    tf_simple(&t, 2, 40 + k * 10, 0, &lace, 1);
  }
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 1920) == 0);

  for (k = 0; k < 4; ++k) {
    ef[k].tag = (unsigned int) (k + 1);
    ef[k].len = 2;
  }
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 10);
  TASK_CHECK(p->data[0] == 0x93 && p->data[1] == 0x04);
  TASK_CHECK(check_packet(p, 0x93, 0, 0, 1920, 0, 0, ef, 4) == 0);
  nestegg_free_opus_packet(p);

  for (k = 0; k < 4; ++k) {
    ef[k].tag = (unsigned int) (k + 5);
    ef[k].len = lens[k];
  }
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 16);
  TASK_CHECK(p->data[0] == 0x93 && p->data[1] == 0x84);
  TASK_CHECK(p->data[2] == 1 && p->data[3] == 2 && p->data[4] == 3);
  TASK_CHECK(check_packet(p, 0x93, 40000000, 0, 1920, 0, 0, ef, 4) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* Code 3 input with VBR lengths and tail padding, zero-length frames, and
   an empty code 1 packet, merged across blocks into one code 3 VBR output. */
static int
case_framing_padding_and_zero_frames(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char padded[12];
  unsigned char empty[1];
  struct test_lace lace;
  struct expect_frame ef[5];

  /* toc 0x83: config 16 (120 samples), code 3.  Count byte 0xc3: VBR,
     padding, 3 frames.  Padding length 3, frame lengths 0 and 4, last
     frame empty; three zero padding bytes at the tail. */
  padded[0] = 0x83;
  padded[1] = 0xc3;
  padded[2] = 0x03;
  padded[3] = 0x00;
  padded[4] = 0x04;
  fill_body(padded + 5, 11, 4);
  padded[9] = 0;
  padded[10] = 0;
  padded[11] = 0;
  empty[0] = 0x81; /* config 16, code 1: two empty frames */

  tf_begin(&t, 1, 0, 500000); /* 0.5 ms timecode units */
  tf_cluster(&t, 0);
  lace.data = padded; lace.len = sizeof padded;
  tf_group(&t, 2, 0, 0, &lace, 1, 0, 0);
  lace.data = empty; lace.len = sizeof empty;
  tf_simple(&t, 2, 15, 0, &lace, 1); /* 7.5 ms: exactly after 360 samples */
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 600) == 0);

  ef[0].tag = 10; ef[0].len = 0;
  ef[1].tag = 11; ef[1].len = 4;
  ef[2].tag = 12; ef[2].len = 0;
  ef[3].tag = 13; ef[3].len = 0;
  ef[4].tag = 14; ef[4].len = 0;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 10);
  TASK_CHECK(p->data[0] == 0x83 && p->data[1] == 0x85);
  TASK_CHECK(p->data[2] == 0 && p->data[3] == 4 &&
             p->data[4] == 0 && p->data[5] == 0);
  TASK_CHECK(check_packet(p, 0x83, 0, 0, 600, 0, 0, ef, 5) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* ------------------------------------------------------------------ */
/* windows group                                                        */

/* Positive DiscardPadding trims the group tail; the following audible
   frame may not join the trimmed tail, so the assembly flushes first. */
static int
case_windows_positive_padding(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char src[5][3];
  struct test_lace laces[2];
  struct expect_frame ef[4];

  tf_begin(&t, 2, 6500000, 0);
  tf_cluster(&t, 0);
  src_code0(src[0], 0x90, 1, 2);
  src_code0(src[1], 0x90, 2, 2);
  laces[0].data = src[0]; laces[0].len = 3;
  laces[1].data = src[1]; laces[1].len = 3;
  tf_simple(&t, 2, 0, 2, laces, 2);
  src_code0(src[2], 0x90, 3, 2);
  src_code0(src[3], 0x90, 4, 2);
  laces[0].data = src[2]; laces[0].len = 3;
  laces[1].data = src[3]; laces[1].len = 3;
  tf_group(&t, 2, 20, 2, laces, 2, 1, 10000000);
  src_code0(src[4], 0x90, 5, 2);
  laces[0].data = src[4]; laces[0].len = 3;
  tf_simple(&t, 2, 40, 0, laces, 1);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 2880) == 0);

  ef[0].tag = 1; ef[0].len = 2;
  ef[1].tag = 2; ef[1].len = 2;
  ef[2].tag = 3; ef[2].len = 2;
  ef[3].tag = 4; ef[3].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 10 && p->data[0] == 0x93 && p->data[1] == 0x04);
  TASK_CHECK(check_packet(p, 0x93, -6500000, 0, 1920, 0, 480, ef, 4) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 5; ef[0].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x90, 33500000, 0, 480, 0, 0, ef, 1) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* Negative DiscardPadding trims the group head; the trimmed samples in
   the middle of the audible stream force a packet boundary. */
static int
case_windows_negative_padding(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char src[5][3];
  struct test_lace laces[3];
  struct expect_frame ef[3];

  tf_begin(&t, 1, 0, 0);
  tf_cluster(&t, 0);
  src_code0(src[0], 0x90, 1, 2);
  laces[0].data = src[0]; laces[0].len = 3;
  tf_simple(&t, 2, 0, 0, laces, 1);
  src_code0(src[1], 0x90, 2, 2);
  src_code0(src[2], 0x90, 3, 2);
  src_code0(src[3], 0x90, 4, 2);
  laces[0].data = src[1]; laces[0].len = 3;
  laces[1].data = src[2]; laces[1].len = 3;
  laces[2].data = src[3]; laces[2].len = 3;
  tf_group(&t, 2, 10, 1, laces, 3, 1, -15000000);
  src_code0(src[4], 0x90, 5, 2);
  laces[0].data = src[4]; laces[0].len = 3;
  tf_simple(&t, 2, 40, 0, laces, 1);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 5760) == 0);

  /* f0 audible, f1 fully trimmed: one trailing trim, no hole yet. */
  ef[0].tag = 1; ef[0].len = 2;
  ef[1].tag = 2; ef[1].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x91, 0, 0, 960, 0, 480, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  /* f2 keeps 240 leading trimmed samples, then f3 and f4 run audible. */
  ef[0].tag = 3; ef[0].len = 2;
  ef[1].tag = 4; ef[1].len = 2;
  ef[2].tag = 5; ef[2].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x93, 10000000, 480, 1440, 240, 0, ef, 3) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* A group trimmed to nothing still emits its frames with a normalized
   all-leading trim so the decoder history is preserved. */
static int
case_windows_fully_trimmed_group(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char src[3][3];
  struct test_lace laces[2];
  struct expect_frame ef[3];

  tf_begin(&t, 1, 0, 0);
  tf_cluster(&t, 0);
  src_code0(src[0], 0x90, 1, 2);
  src_code0(src[1], 0x90, 2, 2);
  laces[0].data = src[0]; laces[0].len = 3;
  laces[1].data = src[1]; laces[1].len = 3;
  tf_group(&t, 2, 0, 2, laces, 2, 1, 20000000);
  src_code0(src[2], 0x90, 3, 2);
  laces[0].data = src[2]; laces[0].len = 3;
  tf_simple(&t, 2, 20, 0, laces, 1);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 5760) == 0);

  ef[0].tag = 1; ef[0].len = 2;
  ef[1].tag = 2; ef[1].len = 2;
  ef[2].tag = 3; ef[2].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x93, 0, 0, 1440, 960, 0, ef, 3) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* DiscardPadding larger than the whole group is a hard error, and the
   reader stays in the terminal error state. */
static int
case_windows_padding_exceeds_group(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  unsigned char src[3];
  struct test_lace lace;

  tf_begin(&t, 1, 0, 0);
  tf_cluster(&t, 0);
  lace.len = src_code0(src, 0x90, 1, 2);
  lace.data = src;
  tf_group(&t, 2, 0, 0, &lace, 1, 1, 20000000);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 960) == 0);
  TASK_CHECK(expect_error(r) == 0);
  TASK_CHECK(expect_error(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* One EBML-laced block split across two outputs: the second output keeps
   the same block base timestamp with a nonzero sample offset. */
static int
case_windows_block_split_offsets(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char src[4][6];
  struct test_lace laces[4];
  struct expect_frame ef[2];
  static const size_t lens[4] = { 2, 3, 4, 5 };
  int k;

  tf_begin(&t, 2, 6500000, 0);
  tf_cluster(&t, 100);
  for (k = 0; k < 4; ++k) {
    laces[k].len = src_code0(src[k], 0x90, (unsigned int) (k + 1), lens[k]);
    laces[k].data = src[k];
  }
  tf_group(&t, 2, 0, 3, laces, 4, 0, 0);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 960) == 0);

  ef[0].tag = 1; ef[0].len = 2;
  ef[1].tag = 2; ef[1].len = 3;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 7 && p->data[0] == 0x92 && p->data[1] == 2);
  TASK_CHECK(check_packet(p, 0x92, 93500000, 0, 960, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 3; ef[0].len = 4;
  ef[1].tag = 4; ef[1].len = 5;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 11 && p->data[0] == 0x92 && p->data[1] == 4);
  TASK_CHECK(check_packet(p, 0x92, 93500000, 960, 960, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* ------------------------------------------------------------------ */
/* streaming group                                                      */

/* Packets of other tracks are skipped; the selected track's frames still
   merge across the interleaved packets. */
static int
case_streaming_interleaved_tracks(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  static unsigned char a[301];
  unsigned char b[4], c[4], d[4];
  static const unsigned char video[] = { 0x10, 0x20 };
  struct test_lace laces[2];
  struct expect_frame ef[2];

  tf_begin(&t, 2, 0, 0);
  tf_cluster(&t, 0);
  laces[0].data = video; laces[0].len = sizeof video;
  tf_simple(&t, 1, 0, 0, laces, 1);
  /* Xiph-laced audio block; first lace size needs two lace bytes. */
  laces[0].len = src_code0(a, 0x90, 1, 299);
  laces[0].data = a;
  laces[1].len = src_code0(b, 0x90, 2, 3);
  laces[1].data = b;
  tf_simple(&t, 2, 0, 1, laces, 2);
  laces[0].data = video; laces[0].len = sizeof video;
  tf_simple(&t, 1, 10, 0, laces, 1);
  laces[0].len = src_code0(c, 0x90, 3, 3);
  laces[0].data = c;
  tf_simple(&t, 2, 20, 0, laces, 1);
  laces[0].data = video; laces[0].len = sizeof video;
  tf_simple(&t, 1, 20, 0, laces, 1);
  laces[0].len = src_code0(d, 0x90, 4, 3);
  laces[0].data = d;
  tf_simple(&t, 2, 30, 0, laces, 1);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 960) == 0);

  ef[0].tag = 1; ef[0].len = 299;
  ef[1].tag = 2; ef[1].len = 3;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x92, 0, 0, 960, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 3; ef[0].len = 3;
  ef[1].tag = 4; ef[1].len = 3;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x91, 20000000, 0, 960, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* A long run of tiny packets is repacketized on the fly: full 120 ms
   outputs, one short tail packet, and a clean EOF. */
static int
case_streaming_many_small_packets(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char src[2];
  struct test_lace lace;
  struct expect_frame ef[12];
  unsigned int k;
  int o;

  tf_begin(&t, 1, 0, 0);
  for (k = 0; k < 2000; ++k) {
    if (k % 200 == 0)
      tf_cluster(&t, (k / 200) * 2000);
    lace.len = src_code0(src, 0x90, k + 1, 1);
    lace.data = src;
    tf_simple(&t, 2, (int) (k % 200) * 10, 0, &lace, 1);
  }
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 5760) == 0);

  for (o = 0; o < 167; ++o) {
    unsigned int frames = o < 166 ? 12 : 8;
    uint32_t decoded = frames * 480;
    int64_t base = (int64_t) o * 120000000;
    for (k = 0; k < frames; ++k) {
      ef[k].tag = (unsigned int) (o * 12) + k + 1;
      ef[k].len = 1;
    }
    TASK_CHECK(step(r, &p) == 0);
    TASK_CHECK(p->data[0] == 0x93);
    TASK_CHECK((p->data[1] & 0x3f) == frames);
    TASK_CHECK((p->data[1] & 0xc0) == 0);
    TASK_CHECK(p->length == 2 + frames);
    TASK_CHECK(check_packet(p, 0x93, base, 0, decoded, 0, 0, ef, frames) == 0);
    nestegg_free_opus_packet(p);
  }

  TASK_CHECK(expect_eof(r) == 0);
  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* Configuration changes, stereo-bit changes, and timestamp gaps each
   force a packet boundary. */
static int
case_streaming_config_and_time_breaks(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  unsigned char src[7][3];
  struct test_lace lace;
  struct expect_frame ef[2];
  static const struct {
    unsigned char toc;
    int timecode;
  } blocks[7] = {
    { 0x90, 0 }, { 0x90, 10 }, { 0x98, 20 }, { 0x98, 40 },
    { 0x9c, 60 }, { 0x9c, 80 }, { 0x9c, 110 }
  };
  int k;

  tf_begin(&t, 2, 0, 0);
  tf_cluster(&t, 0);
  for (k = 0; k < 7; ++k) {
    lace.len = src_code0(src[k], blocks[k].toc, (unsigned int) (k + 1), 2);
    lace.data = src[k];
    tf_simple(&t, 2, blocks[k].timecode, 0, &lace, 1);
  }
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 5760) == 0);

  ef[0].tag = 1; ef[0].len = 2;
  ef[1].tag = 2; ef[1].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x91, 0, 0, 960, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 3; ef[0].len = 2;
  ef[1].tag = 4; ef[1].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x99, 20000000, 0, 1920, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 5; ef[0].len = 2;
  ef[1].tag = 6; ef[1].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x9d, 60000000, 0, 1920, 0, 0, ef, 2) == 0);
  nestegg_free_opus_packet(p);

  ef[0].tag = 7; ef[0].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x9c, 110000000, 0, 960, 0, 0, ef, 1) == 0);
  nestegg_free_opus_packet(p);

  TASK_CHECK(expect_eof(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* A frame longer than the limit and a structurally invalid Opus packet
   both raise a terminal error; packets delivered earlier stay valid. */
static int
case_streaming_error_state(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  nestegg_opus_packet * kept = NULL;
  unsigned char a[3], b[3], c[3], bad[2];
  struct test_lace lace;
  struct expect_frame ef[1];
  unsigned char saved[3];

  /* Oversized single frame: 60 ms where the limit is 20 ms. */
  tf_begin(&t, 1, 0, 0);
  tf_cluster(&t, 0);
  lace.len = src_code0(a, 0x98, 1, 2); lace.data = a;
  tf_simple(&t, 2, 0, 0, &lace, 1);
  lace.len = src_code0(b, 0x98, 2, 2); lace.data = b;
  tf_simple(&t, 2, 20, 0, &lace, 1);
  lace.len = src_code0(c, 0x18, 3, 2); lace.data = c; /* config 3: 2880 */
  tf_simple(&t, 2, 40, 0, &lace, 1);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 960) == 0);
  ef[0].tag = 1; ef[0].len = 2;
  TASK_CHECK(step(r, &kept) == 0);
  TASK_CHECK(check_packet(kept, 0x98, 0, 0, 960, 0, 0, ef, 1) == 0);
  memcpy(saved, kept->data, kept->length > 3 ? 3 : kept->length);
  TASK_CHECK(expect_error(r) == 0);
  TASK_CHECK(expect_error(r) == 0);
  /* The delivered packet is unaffected by the error and by destroy. */
  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  TASK_CHECK(kept->length == 3);
  TASK_CHECK(memcmp(kept->data, saved, 3) == 0);
  TASK_CHECK(kept->data[0] == 0x98);
  nestegg_free_opus_packet(kept);
  tf_destroy(&t);

  /* Malformed Opus packet: code 3 with a zero frame count. */
  ctx = NULL;
  r = NULL;
  p = NULL;
  tf_begin(&t, 1, 0, 0);
  tf_cluster(&t, 0);
  lace.len = src_code0(a, 0x98, 1, 2); lace.data = a;
  tf_simple(&t, 2, 0, 0, &lace, 1);
  lace.len = src_code0(b, 0x98, 2, 2); lace.data = b;
  tf_simple(&t, 2, 20, 0, &lace, 1);
  bad[0] = 0x83; bad[1] = 0x00;
  lace.data = bad; lace.len = 2;
  tf_simple(&t, 2, 40, 0, &lace, 1);
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 960) == 0);
  ef[0].tag = 1; ef[0].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x98, 0, 0, 960, 0, 0, ef, 1) == 0);
  nestegg_free_opus_packet(p);
  TASK_CHECK(expect_error(r) == 0);
  TASK_CHECK(expect_error(r) == 0);

  nestegg_opus_reader_destroy(r);
  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* Destroying the reader mid-stream drops undelivered frames and leaves
   the context right after the consumed source packets. */
static int
case_streaming_destroy_position(void)
{
  struct tfile t;
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = NULL;
  nestegg_opus_packet * p = NULL;
  nestegg_packet * raw = NULL;
  unsigned char src[3][3];
  struct test_lace lace;
  struct expect_frame ef[1];
  unsigned int track = 0;
  uint64_t tstamp = 0;
  int k;

  tf_begin(&t, 1, 0, 0);
  tf_cluster(&t, 0);
  for (k = 0; k < 3; ++k) {
    lace.len = src_code0(src[k], 0x90, (unsigned int) (k + 1), 2);
    lace.data = src[k];
    tf_simple(&t, 2, k * 10, 0, &lace, 1);
  }
  tf_done(&t);

  TASK_CHECK(init_from_buffer(&ctx, &t.file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 480) == 0);
  ef[0].tag = 1; ef[0].len = 2;
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(check_packet(p, 0x90, 0, 0, 480, 0, 0, ef, 1) == 0);
  nestegg_free_opus_packet(p);
  /* The reader has consumed the second block but not delivered it. */
  nestegg_opus_reader_destroy(r);

  TASK_CHECK(nestegg_read_packet(ctx, &raw) == 1);
  TASK_CHECK(nestegg_packet_track(raw, &track) == 0 && track == 1);
  TASK_CHECK(nestegg_packet_tstamp(raw, &tstamp) == 0 && tstamp == 20000000);
  nestegg_free_packet(raw);
  TASK_CHECK(nestegg_read_packet(ctx, &raw) == 0);

  nestegg_destroy(ctx);
  tf_destroy(&t);
  return 0;
}

/* The compiled API consumer runs against a real file, and invalid
   reader configurations fail without consuming media. */
static int
case_streaming_api_contract(void)
{
  struct buffer file = { 0 };
  struct buffer_io io;
  nestegg * ctx = NULL;
  nestegg_opus_reader * r = (nestegg_opus_reader *) (uintptr_t) 1;
  nestegg_opus_packet * p = NULL;
  nestegg_packet * raw = NULL;
  unsigned int track = 99;

  build_av_file(&file, 5000000);
  TASK_CHECK(init_from_buffer(&ctx, &file, &io) == 0);

  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 0) == -1 && r == NULL);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 119) == -1 && r == NULL);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 121) == -1 && r == NULL);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 130) == -1 && r == NULL);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 5761) == -1 && r == NULL);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 5880) == -1 && r == NULL);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 0, 960) == -1 && r == NULL);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 9, 960) == -1 && r == NULL);

  /* Failed creates did not consume media: the first packet is intact. */
  TASK_CHECK(nestegg_read_packet(ctx, &raw) == 1);
  TASK_CHECK(nestegg_packet_track(raw, &track) == 0 && track == 0);
  nestegg_free_packet(raw);

  TASK_CHECK(task_api_contract(ctx) == 1);

  nestegg_destroy(ctx);
  buffer_destroy(&file);

  /* The shared repacket fixture streams through the reader: two laces of
     two frames each, with 720 samples of trailing DiscardPadding. */
  ctx = NULL;
  build_repacket_file(&file);
  TASK_CHECK(init_from_buffer(&ctx, &file, &io) == 0);
  TASK_CHECK(nestegg_opus_reader_create(&r, ctx, 1, 960) == 0);
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 5 && p->data[0] == 0x91);
  TASK_CHECK(p->data[1] == 0x11 && p->data[2] == 0x22 &&
             p->data[3] == 0x33 && p->data[4] == 0x44);
  TASK_CHECK(p->base_ns == -6500000 && p->offset_samples == 0);
  TASK_CHECK(p->decoded_samples == 960 && p->trim_start == 0 &&
             p->trim_end == 0);
  nestegg_free_opus_packet(p);
  TASK_CHECK(step(r, &p) == 0);
  TASK_CHECK(p->length == 5 && p->data[0] == 0x92 && p->data[1] == 1);
  TASK_CHECK(p->data[2] == 0x55 && p->data[3] == 0x66 && p->data[4] == 0x77);
  TASK_CHECK(p->base_ns == -6500000 && p->offset_samples == 960);
  TASK_CHECK(p->decoded_samples == 960 && p->trim_start == 0 &&
             p->trim_end == 720);
  nestegg_free_opus_packet(p);
  TASK_CHECK(expect_eof(r) == 0);
  nestegg_opus_reader_destroy(r);

  nestegg_destroy(ctx);
  buffer_destroy(&file);
  return 0;
}

/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
  { "framing", "code0_single_frame", case_framing_code0 },
  { "framing", "code1_two_equal_frames", case_framing_code1 },
  { "framing", "code2_variable_lengths", case_framing_code2 },
  { "framing", "code3_cbr_and_vbr", case_framing_code3 },
  { "framing", "padding_and_zero_frames", case_framing_padding_and_zero_frames },
  { "windows", "positive_padding_tail_trim", case_windows_positive_padding },
  { "windows", "negative_padding_head_trim", case_windows_negative_padding },
  { "windows", "fully_trimmed_group", case_windows_fully_trimmed_group },
  { "windows", "padding_exceeds_group", case_windows_padding_exceeds_group },
  { "windows", "block_split_offsets", case_windows_block_split_offsets },
  { "streaming", "interleaved_tracks", case_streaming_interleaved_tracks },
  { "streaming", "many_small_packets", case_streaming_many_small_packets },
  { "streaming", "config_and_time_breaks", case_streaming_config_and_time_breaks },
  { "streaming", "error_state", case_streaming_error_state },
  { "streaming", "destroy_position", case_streaming_destroy_position },
  { "streaming", "api_contract", case_streaming_api_contract },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
