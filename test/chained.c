/*
 * Task test for nestegg_init_chained: concatenated WebM members with
 * reordererd TrackNumber/Tracks, per-member TimecodeScale, declared
 * durations longer than the last packet, an empty member, Xiph lacing and
 * a BlockGroup carrying duration/padding/reference/BlockAdditions plus
 * trailing Cues/Tags metadata.
 *
 * Registers the identity, timeline and recovery task_cases consumed by
 * task_support/driver.c.  This file has no main().
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nestegg/nestegg.h"
#include "../task_support/check.h"

/* EBML ids used by the builder. */
#define T_ID_EBML                 0x1a45dfa3U
#define T_ID_EBML_READ_VERSION    0x42f7U
#define T_ID_DOCTYPE              0x4282U
#define T_ID_DOCTYPE_READ_VERSION 0x4285U
#define T_ID_SEGMENT              0x18538067U
#define T_ID_INFO                 0x1549a966U
#define T_ID_TIMECODE_SCALE       0x2ad7b1U
#define T_ID_DURATION             0x4489U
#define T_ID_TRACKS               0x1654ae6bU
#define T_ID_TRACK_ENTRY          0xaeU
#define T_ID_TRACK_NUMBER         0xd7U
#define T_ID_TRACK_UID            0x73c5U
#define T_ID_TRACK_TYPE           0x83U
#define T_ID_FLAG_DEFAULT         0x88U
#define T_ID_LANGUAGE             0x22b59cU
#define T_ID_CODEC_ID             0x86U
#define T_ID_CODEC_PRIVATE        0x63a2U
#define T_ID_CODEC_DELAY          0x56aaU
#define T_ID_SEEK_PREROLL         0x56bbU
#define T_ID_DEFAULT_DURATION     0x23e383U
#define T_ID_VIDEO                0xe0U
#define T_ID_PIXEL_WIDTH          0xb0U
#define T_ID_PIXEL_HEIGHT         0xbaU
#define T_ID_AUDIO                0xe1U
#define T_ID_SAMPLING_FREQUENCY   0xb5U
#define T_ID_CHANNELS              0x9fU
#define T_ID_CLUSTER              0x1f43b675U
#define T_ID_TIMECODE             0xe7U
#define T_ID_SIMPLE_BLOCK         0xa3U
#define T_ID_BLOCK_GROUP          0xa0U
#define T_ID_BLOCK                0xa1U
#define T_ID_BLOCK_DURATION       0x9bU
#define T_ID_REFERENCE_BLOCK      0xfbU
#define T_ID_DISCARD_PADDING      0x75a2U
#define T_ID_BLOCK_ADDITIONS      0x75a1U
#define T_ID_BLOCK_MORE           0xa6U
#define T_ID_BLOCK_ADD_ID         0xeeU
#define T_ID_BLOCK_ADDITIONAL     0xa5U
#define T_ID_CUES                 0x1c53bb6bU
#define T_ID_CUE_POINT            0xbbU
#define T_ID_CUE_TIME             0xb3U
#define T_ID_CUE_TRACK_POSITIONS  0xb7U
#define T_ID_CUE_TRACK            0xf7U
#define T_ID_CUE_CLUSTER_POSITION 0xf1U
#define T_ID_TAGS                 0x1254c367U
#define T_ID_TAG                  0x7373U
#define T_ID_VOID                 0xecU

struct buffer {
  unsigned char * data;
  size_t length;
  size_t capacity;
};

static void
buf_reserve(struct buffer * b, size_t extra)
{
  size_t required;
  size_t capacity;
  unsigned char * data;

  if (extra <= (size_t) -1 - b->length && b->length + extra <= b->capacity)
    return;
  required = b->length + extra;
  capacity = b->capacity ? b->capacity : 256;
  while (capacity < required)
    capacity *= 2;
  data = realloc(b->data, capacity);
  if (!data)
    abort();
  b->data = data;
  b->capacity = capacity;
}

static void
buf_put(struct buffer * b, void const * data, size_t length)
{
  buf_reserve(b, length);
  memcpy(b->data + b->length, data, length);
  b->length += length;
}

static void
buf_put_byte(struct buffer * b, unsigned char value)
{
  buf_put(b, &value, 1);
}

static void
buf_put_be(struct buffer * b, uint64_t value, unsigned int width)
{
  unsigned int i;
  for (i = width; i > 0; --i)
    buf_put_byte(b, (unsigned char) (value >> ((i - 1) * 8)));
}

static void
buf_put_id(struct buffer * b, uint32_t id)
{
  unsigned int width;
  if (id > 0xffffffU)
    width = 4;
  else if (id > 0xffffU)
    width = 3;
  else if (id > 0xffU)
    width = 2;
  else
    width = 1;
  buf_put_be(b, id, width);
}

static unsigned int
vint_size_width(size_t size)
{
  uint64_t limit;
  unsigned int width;
  for (width = 1; width <= 8; ++width) {
    limit = (UINT64_C(1) << (7 * width)) - 1;
    if ((uint64_t) size < limit)
      return width;
  }
  abort();
}

static void
buf_put_size(struct buffer * b, size_t size)
{
  unsigned int width = vint_size_width(size);
  uint64_t encoded = (uint64_t) size | (UINT64_C(1) << (7 * width));
  buf_put_be(b, encoded, width);
}

static void
buf_put_vint(struct buffer * b, uint64_t value)
{
  uint64_t limit;
  uint64_t encoded;
  unsigned int width;
  for (width = 1; width <= 8; ++width) {
    limit = (UINT64_C(1) << (7 * width)) - 1;
    if (value < limit)
      break;
  }
  encoded = value | (UINT64_C(1) << (7 * width));
  buf_put_be(b, encoded, width);
}

static void
buf_put_master(struct buffer * b, uint32_t id, struct buffer const * payload)
{
  buf_put_id(b, id);
  buf_put_size(b, payload->length);
  buf_put(b, payload->data, payload->length);
}

static void
buf_put_uint(struct buffer * b, uint32_t id, uint64_t value)
{
  unsigned int width = 1;
  while (width < 8 && value >= (UINT64_C(1) << (width * 8)))
    ++width;
  buf_put_id(b, id);
  buf_put_size(b, width);
  buf_put_be(b, value, width);
}

static void
buf_put_sint(struct buffer * b, uint32_t id, int64_t value, unsigned int width)
{
  buf_put_id(b, id);
  buf_put_size(b, width);
  buf_put_be(b, (uint64_t) value, width);
}

static void
buf_put_string(struct buffer * b, uint32_t id, char const * value)
{
  size_t length = strlen(value);
  buf_put_id(b, id);
  buf_put_size(b, length);
  buf_put(b, value, length);
}

static void
buf_put_binary(struct buffer * b, uint32_t id, unsigned char const * data,
               size_t length)
{
  buf_put_id(b, id);
  buf_put_size(b, length);
  if (length)
    buf_put(b, data, length);
}

static void
buf_put_float64(struct buffer * b, uint32_t id, double value)
{
  uint64_t bits;
  memcpy(&bits, &value, sizeof(bits));
  buf_put_id(b, id);
  buf_put_size(b, 8);
  buf_put_be(b, bits, 8);
}

static void
buf_destroy(struct buffer * b)
{
  free(b->data);
  memset(b, 0, sizeof(*b));
}

static void
put_ebml_header(struct buffer * file)
{
  struct buffer payload = { 0 };
  buf_put_uint(&payload, T_ID_EBML_READ_VERSION, 1);
  buf_put_string(&payload, T_ID_DOCTYPE, "webm");
  buf_put_uint(&payload, T_ID_DOCTYPE_READ_VERSION, 2);
  buf_put_master(file, T_ID_EBML, &payload);
  buf_destroy(&payload);
}

/* Track configuration shared (by UID) across all members. */
struct track_cfg {
  uint64_t number;
  uint64_t uid;
  unsigned int type;            /* 1 = video, 2 = audio */
  char const * codec;
  unsigned int width;
  unsigned int height;
  double rate;
  unsigned int channels;
  uint64_t default_duration;
  uint64_t codec_delay;
  uint64_t seek_preroll;
  unsigned char const * private_data;
  size_t private_length;
  int private_present;          /* emit CodecPrivate even when length 0 */
  char const * language;
  unsigned int flag_default;
};

static unsigned char const vp8_private[3] = { 0x30, 0x01, 0x02 };

static struct track_cfg const cfg_video_m1 = {
  42, 101, 1, "V_VP8", 16, 9, 0.0, 0, 40000000ULL, 0, 0,
  vp8_private, sizeof(vp8_private), 1, "eng", 1
};
static struct track_cfg const cfg_audio_m1 = {
  7, 202, 2, "A_OPUS", 0, 0, 48000.0, 2, 20000000ULL, 6500000ULL,
  20000000ULL, NULL, 0, 0, "eng", 1
};
/* Member 2: same UIDs/configs, renumbered and reordered; the audio track
   carries an explicitly empty CodecPrivate. */
static struct track_cfg const cfg_audio_m2 = {
  9, 202, 2, "A_OPUS", 0, 0, 48000.0, 2, 20000000ULL, 6500000ULL,
  20000000ULL, (unsigned char const *) "", 0, 1, "fra", 1
};
static struct track_cfg const cfg_video_m2 = {
  77, 101, 1, "V_VP8", 16, 9, 0.0, 0, 40000000ULL, 0, 0,
  vp8_private, sizeof(vp8_private), 1, "eng", 0
};
/* Member 3: yet another numbering/order; audio omits CodecPrivate entirely
   (equivalent to the empty one in member 2); language/default differ. */
static struct track_cfg const cfg_audio_m3 = {
  77, 202, 2, "A_OPUS", 0, 0, 48000.0, 2, 20000000ULL, 6500000ULL,
  20000000ULL, NULL, 0, 0, "spa", 0
};
static struct track_cfg const cfg_video_m3 = {
  9, 101, 1, "V_VP8", 16, 9, 0.0, 0, 40000000ULL, 0, 0,
  vp8_private, sizeof(vp8_private), 1, "eng", 1
};
/* Incompatible variant of member 2's video: different CodecID. */
static struct track_cfg const cfg_video_m2_bad = {
  77, 101, 1, "V_VP9", 16, 9, 0.0, 0, 40000000ULL, 0, 0,
  vp8_private, sizeof(vp8_private), 1, "eng", 0
};

static void
build_track_entry(struct buffer * tracks, struct track_cfg const * cfg)
{
  struct buffer entry = { 0 };
  struct buffer params = { 0 };

  buf_put_uint(&entry, T_ID_TRACK_NUMBER, cfg->number);
  buf_put_uint(&entry, T_ID_TRACK_UID, cfg->uid);
  buf_put_uint(&entry, T_ID_TRACK_TYPE, cfg->type);
  buf_put_uint(&entry, T_ID_FLAG_DEFAULT, cfg->flag_default);
  if (cfg->language)
    buf_put_string(&entry, T_ID_LANGUAGE, cfg->language);
  buf_put_string(&entry, T_ID_CODEC_ID, cfg->codec);
  if (cfg->private_present)
    buf_put_binary(&entry, T_ID_CODEC_PRIVATE, cfg->private_data,
                   cfg->private_length);
  buf_put_uint(&entry, T_ID_CODEC_DELAY, cfg->codec_delay);
  buf_put_uint(&entry, T_ID_SEEK_PREROLL, cfg->seek_preroll);
  if (cfg->default_duration)
    buf_put_uint(&entry, T_ID_DEFAULT_DURATION, cfg->default_duration);

  if (cfg->type == 1) {
    buf_put_uint(&params, T_ID_PIXEL_WIDTH, cfg->width);
    buf_put_uint(&params, T_ID_PIXEL_HEIGHT, cfg->height);
    buf_put_master(&entry, T_ID_VIDEO, &params);
  } else {
    buf_put_float64(&params, T_ID_SAMPLING_FREQUENCY, cfg->rate);
    buf_put_uint(&params, T_ID_CHANNELS, cfg->channels);
    buf_put_master(&entry, T_ID_AUDIO, &params);
  }

  buf_put_master(tracks, T_ID_TRACK_ENTRY, &entry);
  buf_destroy(&entry);
  buf_destroy(&params);
}

/* Append a plain (unlaced) SimpleBlock to cluster payload @cl. */
static void
put_simple(struct buffer * cl, uint64_t track_number, int16_t rel_tc,
           unsigned char flags, unsigned char const * frames, size_t length)
{
  struct buffer block = { 0 };
  buf_put_vint(&block, track_number);
  buf_put_be(&block, (uint64_t) (int64_t) rel_tc, 2);
  buf_put_byte(&block, flags);
  buf_put(&block, frames, length);
  buf_put_master(cl, T_ID_SIMPLE_BLOCK, &block);
  buf_destroy(&block);
}

/* Minimal Cues element (its contents are only skipped by the reader). */
static void
put_cues_tail(struct buffer * seg, uint64_t track_number)
{
  struct buffer cues = { 0 };
  struct buffer point = { 0 };
  struct buffer positions = { 0 };

  buf_put_uint(&positions, T_ID_CUE_TRACK, track_number);
  buf_put_uint(&positions, T_ID_CUE_CLUSTER_POSITION, 0);
  buf_put_master(&point, T_ID_CUE_TRACK_POSITIONS, &positions);
  buf_put_uint(&point, T_ID_CUE_TIME, 0);
  buf_put_master(&cues, T_ID_CUE_POINT, &point);
  buf_put_master(seg, T_ID_CUES, &cues);

  buf_destroy(&positions);
  buf_destroy(&point);
  buf_destroy(&cues);
}

/* A Tags element carrying a Void child; must be skipped as metadata. */
static void
put_tags_tail(struct buffer * seg)
{
  struct buffer tags = { 0 };
  struct buffer tag = { 0 };
  struct buffer void_payload = { 0 };

  buf_put_byte(&void_payload, 0x00);
  buf_put_byte(&void_payload, 0x00);
  buf_put_master(&tag, T_ID_VOID, &void_payload);
  buf_put_master(&tags, T_ID_TAG, &tag);
  buf_put_master(seg, T_ID_TAGS, &tags);

  buf_destroy(&void_payload);
  buf_destroy(&tag);
  buf_destroy(&tags);
}

/* Layout offsets needed to place the one-shot IO failure precisely. */
struct chain_layout {
  size_t p4_in_m3;             /* P4 SimpleBlock start inside member 3 */
  size_t p4_in_chain;          /* ...and inside the joined chain file */
};

/* Member 1: public order video(uid101,number42), audio(uid202,number7);
   TimecodeScale 1e6; declared Duration 120 ticks = 120 ms while the last
   packet is at 40 ms. */
static void
build_m1(struct buffer * file)
{
  struct buffer seg = { 0 };
  struct buffer info = { 0 };
  struct buffer tracks = { 0 };
  struct buffer cl = { 0 };
  static unsigned char const p1[] = { 0x10, 0x01 };
  static unsigned char const p2[] = { 0xB1 };
  static unsigned char const p3[] = { 0x10, 0x03, 0x04 };

  put_ebml_header(file);

  buf_put_uint(&info, T_ID_TIMECODE_SCALE, 1000000ULL);
  buf_put_float64(&info, T_ID_DURATION, 120.0);
  buf_put_master(&seg, T_ID_INFO, &info);

  build_track_entry(&tracks, &cfg_video_m1);
  build_track_entry(&tracks, &cfg_audio_m1);
  buf_put_master(&seg, T_ID_TRACKS, &tracks);

  buf_put_uint(&cl, T_ID_TIMECODE, 10);
  put_simple(&cl, 42, 0, 0x80, p1, sizeof(p1));
  put_simple(&cl, 7, 0, 0x00, p2, sizeof(p2));
  put_simple(&cl, 42, 30, 0x80, p3, sizeof(p3));
  buf_put_master(&seg, T_ID_CLUSTER, &cl);

  put_cues_tail(&seg, 42);

  buf_put_master(file, T_ID_SEGMENT, &seg);

  buf_destroy(&info);
  buf_destroy(&tracks);
  buf_destroy(&cl);
  buf_destroy(&seg);
}

/* Member 2: empty (Cluster with only a Timecode), reordered/renumbered
   tracks, same TimecodeScale, declared Duration 50 ticks = 50 ms which
   advances the cumulative base for member 3.  @bad_codec builds the
   incompatible second-member variant. */
static void
build_m2(struct buffer * file, int bad_codec)
{
  struct buffer seg = { 0 };
  struct buffer info = { 0 };
  struct buffer tracks = { 0 };
  struct buffer cl = { 0 };

  put_ebml_header(file);

  buf_put_uint(&info, T_ID_TIMECODE_SCALE, 1000000ULL);
  buf_put_float64(&info, T_ID_DURATION, 50.0);
  buf_put_master(&seg, T_ID_INFO, &info);

  build_track_entry(&tracks, &cfg_audio_m2);
  build_track_entry(&tracks, bad_codec ? &cfg_video_m2_bad : &cfg_video_m2);
  buf_put_master(&seg, T_ID_TRACKS, &tracks);

  buf_put_uint(&cl, T_ID_TIMECODE, 0);
  buf_put_master(&seg, T_ID_CLUSTER, &cl);

  buf_put_master(file, T_ID_SEGMENT, &seg);

  buf_destroy(&info);
  buf_destroy(&tracks);
  buf_destroy(&cl);
  buf_destroy(&seg);
}

/* Member 3: different TimecodeScale (2e6), another reordering/numbering;
   P4 is an Xiph-laced video SimpleBlock (3 frames); P5 is an audio
   BlockGroup with duration, discard padding, reference and BlockAdditions;
   a Tags element follows the Cluster. */
static void
build_m3(struct buffer * file, struct chain_layout * layout)
{
  struct buffer seg = { 0 };
  struct buffer info = { 0 };
  struct buffer tracks = { 0 };
  struct buffer cl = { 0 };
  struct buffer block4 = { 0 };
  struct buffer block5 = { 0 };
  struct buffer group5 = { 0 };
  struct buffer additions = { 0 };
  struct buffer more = { 0 };
  static unsigned char const f0[] = { 0xE0, 0xE1 };
  static unsigned char const f1[] = { 0xE2, 0xE3, 0xE4 };
  static unsigned char const f2[] = { 0xE5, 0xE6, 0xE7, 0xE8 };
  static unsigned char const aframe[] = { 0xC1, 0xC2 };
  static unsigned char const add_data[] = { 0xDE, 0xAD };
  size_t cluster_elem_in_seg;
  size_t p4_in_cluster_payload;
  size_t seg_header_len;
  size_t ebml_header_len;

  ebml_header_len = file->length;
  put_ebml_header(file);
  ebml_header_len = file->length - ebml_header_len;

  buf_put_uint(&info, T_ID_TIMECODE_SCALE, 2000000ULL);
  buf_put_float64(&info, T_ID_DURATION, 80.0);
  buf_put_master(&seg, T_ID_INFO, &info);

  build_track_entry(&tracks, &cfg_audio_m3);
  build_track_entry(&tracks, &cfg_video_m3);
  buf_put_master(&seg, T_ID_TRACKS, &tracks);

  buf_put_uint(&cl, T_ID_TIMECODE, 5);

  /* P4: Xiph lacing, 3 frames, lace sizes 2 and 3, last frame remainder 4. */
  p4_in_cluster_payload = cl.length;
  buf_put_vint(&block4, 9);                 /* TrackNumber (member-local) */
  buf_put_be(&block4, 0, 2);                /* relative timecode 0 */
  buf_put_byte(&block4, 0x82);              /* keyframe + Xiph lacing (1<<1) */
  buf_put_byte(&block4, 2);                 /* frame count - 1 */
  buf_put_byte(&block4, 2);                 /* lace size frame 0 */
  buf_put_byte(&block4, 3);                 /* lace size frame 1 */
  buf_put(&block4, f0, sizeof(f0));
  buf_put(&block4, f1, sizeof(f1));
  buf_put(&block4, f2, sizeof(f2));
  buf_put_master(&cl, T_ID_SIMPLE_BLOCK, &block4);

  /* P5: Block inside a BlockGroup with companion metadata. */
  buf_put_vint(&block5, 77);                /* TrackNumber (member-local) */
  buf_put_be(&block5, 0, 2);
  buf_put_byte(&block5, 0x00);              /* no lacing */
  buf_put(&block5, aframe, sizeof(aframe));
  buf_put_master(&group5, T_ID_BLOCK, &block5);

  buf_put_uint(&group5, T_ID_BLOCK_DURATION, 2); /* 2 ticks * 2e6 = 4 ms */
  buf_put_sint(&group5, T_ID_REFERENCE_BLOCK, -1, 1);
  buf_put_sint(&group5, T_ID_DISCARD_PADDING, -2000000, 8);

  buf_put_uint(&more, T_ID_BLOCK_ADD_ID, 1);
  buf_put_binary(&more, T_ID_BLOCK_ADDITIONAL, add_data, sizeof(add_data));
  buf_put_master(&additions, T_ID_BLOCK_MORE, &more);
  buf_put_master(&group5, T_ID_BLOCK_ADDITIONS, &additions);

  buf_put_master(&cl, T_ID_BLOCK_GROUP, &group5);

  cluster_elem_in_seg = seg.length;
  buf_put_master(&seg, T_ID_CLUSTER, &cl);

  put_tags_tail(&seg);

  seg_header_len = 4 + vint_size_width(seg.length); /* ID_SEGMENT is 4 bytes */
  buf_put_master(file, T_ID_SEGMENT, &seg);

  if (layout) {
    size_t cluster_header_len = 4 + vint_size_width(cl.length);
    layout->p4_in_m3 = ebml_header_len + seg_header_len +
                       cluster_elem_in_seg + cluster_header_len +
                       p4_in_cluster_payload;
  }

  buf_destroy(&block4);
  buf_destroy(&block5);
  buf_destroy(&group5);
  buf_destroy(&additions);
  buf_destroy(&more);
  buf_destroy(&info);
  buf_destroy(&tracks);
  buf_destroy(&cl);
  buf_destroy(&seg);
}

struct chain_parts {
  struct buffer m1;
  struct buffer m2;
  struct buffer m3;
  struct buffer chain;
  struct chain_layout layout;
};

/* Member with an UNKNOWN-length Segment (one-byte all-ones size vint):
   it ends at the next EBML header (the following member 3) or clean EOF.
   Its declared Duration still advances the cumulative timeline base. */
static void
build_unknown_middle(struct buffer * file)
{
  struct buffer seg = { 0 };
  struct buffer info = { 0 };
  struct buffer tracks = { 0 };
  struct buffer cl = { 0 };
  struct buffer block = { 0 };
  static unsigned char const uframe[] = { 0x77 };

  put_ebml_header(file);

  buf_put_uint(&info, T_ID_TIMECODE_SCALE, 1000000ULL);
  buf_put_float64(&info, T_ID_DURATION, 30.0);
  buf_put_master(&seg, T_ID_INFO, &info);

  /* Same UID set and configuration as member 1. */
  build_track_entry(&tracks, &cfg_video_m1);
  build_track_entry(&tracks, &cfg_audio_m1);
  buf_put_master(&seg, T_ID_TRACKS, &tracks);

  buf_put_uint(&cl, T_ID_TIMECODE, 0);
  buf_put_vint(&block, 42);                 /* member-local TrackNumber */
  buf_put_be(&block, 0, 2);                 /* relative timecode 0 */
  buf_put_byte(&block, 0x80);               /* keyframe */
  buf_put(&block, uframe, sizeof(uframe));
  buf_put_master(&cl, T_ID_SIMPLE_BLOCK, &block);
  buf_put_master(&seg, T_ID_CLUSTER, &cl);

  /* Segment id followed by the unknown-size marker 0xFF (1-byte vint with
     all data bits set); the payload follows with no declared length. */
  buf_put_id(file, T_ID_SEGMENT);
  buf_put_byte(file, 0xff);
  buf_put(file, seg.data, seg.length);

  buf_destroy(&block);
  buf_destroy(&cl);
  buf_destroy(&tracks);
  buf_destroy(&info);
  buf_destroy(&seg);
}

static void
chain_build(struct chain_parts * p, int bad_m2)
{
  memset(p, 0, sizeof(*p));
  build_m1(&p->m1);
  build_m2(&p->m2, bad_m2);
  build_m3(&p->m3, &p->layout);
  buf_put(&p->chain, p->m1.data, p->m1.length);
  buf_put(&p->chain, p->m2.data, p->m2.length);
  buf_put(&p->chain, p->m3.data, p->m3.length);
  p->layout.p4_in_chain = p->m1.length + p->m2.length + p->layout.p4_in_m3;
}

static void
chain_destroy(struct chain_parts * p)
{
  buf_destroy(&p->m1);
  buf_destroy(&p->m2);
  buf_destroy(&p->m3);
  buf_destroy(&p->chain);
}

/* Memory nestegg_io. */
struct mem_io {
  unsigned char const * data;
  size_t length;
  size_t offset;
};

static int64_t
mem_read(void * destination, size_t length, void * userdata)
{
  struct mem_io * io = userdata;
  size_t available = io->length - io->offset;

  if (length > available)
    length = available;
  if (length == 0)
    return 0;
  memcpy(destination, io->data + io->offset, length);
  io->offset += length;
  return (int64_t) length;
}

static int
mem_seek(int64_t offset, int whence, void * userdata)
{
  struct mem_io * io = userdata;
  int64_t position;

  if (whence == NESTEGG_SEEK_SET)
    position = offset;
  else if (whence == NESTEGG_SEEK_CUR)
    position = (int64_t) io->offset + offset;
  else if (whence == NESTEGG_SEEK_END)
    position = (int64_t) io->length + offset;
  else
    return -1;
  if (position < 0 || (uint64_t) position > io->length)
    return -1;
  io->offset = (size_t) position;
  return 0;
}

static int64_t
mem_tell(void * userdata)
{
  return (int64_t) ((struct mem_io *) userdata)->offset;
}

static int
open_mem_chained(nestegg ** ctx, struct mem_io * io, struct buffer const * file)
{
  nestegg_io nio;
  memset(&nio, 0, sizeof(nio));
  io->data = file->data;
  io->length = file->length;
  io->offset = 0;
  nio.read = mem_read;
  nio.seek = mem_seek;
  nio.tell = mem_tell;
  nio.userdata = io;
  return nestegg_init_chained(ctx, nio, NULL, -1);
}

static int
open_mem_legacy(nestegg ** ctx, struct mem_io * io, struct buffer const * file)
{
  nestegg_io nio;
  memset(&nio, 0, sizeof(nio));
  io->data = file->data;
  io->length = file->length;
  io->offset = 0;
  nio.read = mem_read;
  nio.seek = mem_seek;
  nio.tell = mem_tell;
  nio.userdata = io;
  return nestegg_init(ctx, nio, NULL, -1);
}

/* Fault-injecting IO: serves at most @chunk bytes per callback and fails
   exactly once (return -1) when the callback entry offset reaches
   @fail_at. */
struct fault_io {
  unsigned char const * data;
  size_t length;
  size_t offset;
  size_t chunk;
  size_t fail_at;
  int armed;
  int fired;
  size_t fired_at;
};

static int64_t
fault_read(void * destination, size_t length, void * userdata)
{
  struct fault_io * io = userdata;
  size_t available;

  if (io->armed && !io->fired && io->offset >= io->fail_at) {
    io->fired = 1;
    io->fired_at = io->offset;
    return -1;
  }
  if (length > io->chunk)
    length = io->chunk;
  available = io->length - io->offset;
  if (length > available)
    length = available;
  if (length == 0)
    return 0;
  memcpy(destination, io->data + io->offset, length);
  io->offset += length;
  return (int64_t) length;
}

static int
fault_seek(int64_t offset, int whence, void * userdata)
{
  struct fault_io * io = userdata;
  if (whence != NESTEGG_SEEK_SET || offset < 0 ||
      (uint64_t) offset > io->length)
    return -1;
  io->offset = (size_t) offset;
  return 0;
}

static int64_t
fault_tell(void * userdata)
{
  return (int64_t) ((struct fault_io *) userdata)->offset;
}

static int
open_fault_chained(nestegg ** ctx, struct fault_io * io,
                   struct buffer const * file, size_t fail_at)
{
  nestegg_io nio;
  memset(&nio, 0, sizeof(nio));
  io->data = file->data;
  io->length = file->length;
  io->offset = 0;
  io->chunk = 1;
  io->fail_at = fail_at;
  io->armed = 0;
  io->fired = 0;
  io->fired_at = 0;
  nio.read = fault_read;
  nio.seek = fault_seek;
  nio.tell = fault_tell;
  nio.userdata = io;
  return nestegg_init_chained(ctx, nio, NULL, -1);
}

/* Expected packet sequence for the constructed chain. */
struct pkt_expect {
  unsigned int track;
  uint64_t tstamp;
  unsigned int frames;
  size_t frame_len[4];
  unsigned char frame_data[4][8];
  int keyframe;                    /* -1 = do not check */
  int has_duration;
  uint64_t duration;
  int has_discard;
  int64_t discard;
  int has_ref;
  int64_t ref;
  int has_add;
  unsigned int add_id;
  size_t add_len;
  unsigned char add_data[8];
};

static struct pkt_expect const expected[5] = {
  { 0, 10000000ULL, 1, { 2 }, { { 0x10, 0x01 } }, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 } },
  { 1, 10000000ULL, 1, { 1 }, { { 0xB1 } }, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 } },
  { 0, 40000000ULL, 1, { 3 }, { { 0x10, 0x03, 0x04 } }, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 } },
  { 0, 180000000ULL, 3, { 2, 3, 4 },
    { { 0xE0, 0xE1 }, { 0xE2, 0xE3, 0xE4 }, { 0xE5, 0xE6, 0xE7, 0xE8 } }, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 } },
  { 1, 180000000ULL, 1, { 2 }, { { 0xC1, 0xC2 } }, 0,
    1, 4000000ULL, 1, (int64_t) -2000000, 1, (int64_t) -1,
    1, 1, 2, { 0xDE, 0xAD } }
};

static int
check_packet(nestegg_packet * pkt, struct pkt_expect const * e)
{
  unsigned int track = 999;
  unsigned int count = 0;
  unsigned int i;
  uint64_t tstamp = 0;
  uint64_t duration = 0;
  int64_t discard = 0;
  int64_t reference = 0;
  unsigned char * data = NULL;
  size_t length = 0;

  TASK_CHECK(nestegg_packet_track(pkt, &track) == 0);
  TASK_CHECK(track == e->track);
  TASK_CHECK(nestegg_packet_tstamp(pkt, &tstamp) == 0);
  TASK_CHECK(tstamp == e->tstamp);
  TASK_CHECK(nestegg_packet_count(pkt, &count) == 0);
  TASK_CHECK(count == e->frames);

  for (i = 0; i < count; ++i) {
    TASK_CHECK(nestegg_packet_data(pkt, i, &data, &length) == 0);
    TASK_CHECK(length == e->frame_len[i]);
    TASK_CHECK(memcmp(data, e->frame_data[i], length) == 0);
  }

  if (e->keyframe >= 0)
    TASK_CHECK((int) nestegg_packet_has_keyframe(pkt) == e->keyframe);

  if (e->has_duration) {
    TASK_CHECK(nestegg_packet_duration(pkt, &duration) == 0);
    TASK_CHECK(duration == e->duration);
  } else {
    TASK_CHECK(nestegg_packet_duration(pkt, &duration) == -1);
  }

  if (e->has_discard) {
    TASK_CHECK(nestegg_packet_discard_padding(pkt, &discard) == 0);
    TASK_CHECK(discard == e->discard);
  } else {
    TASK_CHECK(nestegg_packet_discard_padding(pkt, &discard) == -1);
  }

  if (e->has_ref) {
    TASK_CHECK(nestegg_packet_reference_block(pkt, &reference) == 0);
    TASK_CHECK(reference == e->ref);
  } else {
    TASK_CHECK(nestegg_packet_reference_block(pkt, &reference) == -1);
  }

  if (e->has_add) {
    unsigned char * add = NULL;
    size_t add_len = 0;
    TASK_CHECK(nestegg_packet_additional_data(pkt, e->add_id, &add,
                                              &add_len) == 0);
    TASK_CHECK(add_len == e->add_len);
    TASK_CHECK(memcmp(add, e->add_data, add_len) == 0);
  }

  return 0;
}

static int
read_exact_sequence(nestegg * ctx, unsigned int first, unsigned int last)
{
  unsigned int i;
  for (i = first; i <= last; ++i) {
    nestegg_packet * pkt = NULL;
    int status = nestegg_read_packet(ctx, &pkt);
    TASK_CHECK(status == 1);
    TASK_CHECK(pkt != NULL);
    if (check_packet(pkt, &expected[i]) != 0) {
      nestegg_free_packet(pkt);
      return 1;
    }
    nestegg_free_packet(pkt);
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* identity group                                                      */
/* ------------------------------------------------------------------ */

static int
case_identity_metadata(void)
{
  struct chain_parts parts;
  struct mem_io io;
  nestegg * ctx = NULL;
  nestegg * legacy = NULL;
  struct mem_io legacy_io;
  unsigned int tracks = 0;
  uint64_t scale = 0;
  nestegg_video_params vparams;
  nestegg_audio_params aparams;
  nestegg_packet * pkt = NULL;
  uint64_t frames = 0;

  chain_build(&parts, 0);

  TASK_CHECK(open_mem_chained(&ctx, &io, &parts.chain) == 0);
  TASK_CHECK(ctx != NULL);

  TASK_CHECK(nestegg_track_count(ctx, &tracks) == 0);
  TASK_CHECK(tracks == 2);

  /* Public queries always describe the FIRST member's order/config even
     though later members renumber and reorder their Tracks. */
  TASK_CHECK(nestegg_track_type(ctx, 0) == NESTEGG_TRACK_VIDEO);
  TASK_CHECK(nestegg_track_codec_id(ctx, 0) == NESTEGG_CODEC_VP8);
  TASK_CHECK(nestegg_track_type(ctx, 1) == NESTEGG_TRACK_AUDIO);
  TASK_CHECK(nestegg_track_codec_id(ctx, 1) == NESTEGG_CODEC_OPUS);

  TASK_CHECK(nestegg_tstamp_scale(ctx, &scale) == 0);
  TASK_CHECK(scale == 1000000ULL);

  TASK_CHECK(nestegg_track_video_params(ctx, 0, &vparams) == 0);
  TASK_CHECK(vparams.width == 16);
  TASK_CHECK(vparams.height == 9);
  TASK_CHECK(vparams.display_width == 16);
  TASK_CHECK(vparams.display_height == 9);
  TASK_CHECK(nestegg_track_codec_data_count(ctx, 0, &tracks) == 0);
  TASK_CHECK(tracks == 0);
  {
    uint64_t default_duration = 0;
    TASK_CHECK(nestegg_track_default_duration(ctx, 0, &default_duration) == 0);
    TASK_CHECK(default_duration == 40000000ULL);
  }

  TASK_CHECK(nestegg_track_audio_params(ctx, 1, &aparams) == 0);
  TASK_CHECK(aparams.rate == 48000.0);
  TASK_CHECK(aparams.channels == 2);
  TASK_CHECK(aparams.codec_delay == 6500000ULL);
  TASK_CHECK(aparams.seek_preroll == 20000000ULL);
  {
    uint64_t default_duration = 0;
    TASK_CHECK(nestegg_track_default_duration(ctx, 1, &default_duration) == 0);
    TASK_CHECK(default_duration == 20000000ULL);
  }
  TASK_CHECK(nestegg_track_encoding(ctx, 0) == NESTEGG_ENCODING_COMPRESSION);
  TASK_CHECK(nestegg_track_encoding(ctx, 1) == NESTEGG_ENCODING_COMPRESSION);

  /* Chained mode is sequential-only: the seek/scan entries fail without
     moving the cursor. */
  TASK_CHECK(nestegg_track_seek(ctx, 0, 0) == -1);
  TASK_CHECK(nestegg_offset_seek(ctx, 0) == -1);
  TASK_CHECK(nestegg_read_last_packet(ctx, 0, &pkt) == -1);
  TASK_CHECK(pkt == NULL);
  TASK_CHECK(nestegg_read_total_frames_count(ctx, &frames) == -1);
  TASK_CHECK(frames == 0);

  /* The cursor is still at the first cluster: the first packet is P1. */
  TASK_CHECK(nestegg_read_packet(ctx, &pkt) == 1);
  TASK_CHECK(pkt != NULL);
  if (check_packet(pkt, &expected[0]) != 0) {
    nestegg_free_packet(pkt);
    nestegg_destroy(ctx);
    chain_destroy(&parts);
    return 1;
  }
  nestegg_free_packet(pkt);
  nestegg_destroy(ctx);

  /* The plain entry on the standalone first member keeps its original
     indexing/parsing behavior and the same public track identity. */
  TASK_CHECK(open_mem_legacy(&legacy, &legacy_io, &parts.m1) == 0);
  TASK_CHECK(legacy != NULL);
  TASK_CHECK(nestegg_track_count(legacy, &tracks) == 0);
  TASK_CHECK(tracks == 2);
  TASK_CHECK(nestegg_track_type(legacy, 0) == NESTEGG_TRACK_VIDEO);
  TASK_CHECK(nestegg_track_codec_id(legacy, 0) == NESTEGG_CODEC_VP8);
  TASK_CHECK(nestegg_track_type(legacy, 1) == NESTEGG_TRACK_AUDIO);
  TASK_CHECK(nestegg_track_codec_id(legacy, 1) == NESTEGG_CODEC_OPUS);
  TASK_CHECK(read_exact_sequence(legacy, 0, 2) == 0);
  {
    int status = nestegg_read_packet(legacy, &pkt);
    TASK_CHECK(status == 0);
  }
  nestegg_destroy(legacy);

  chain_destroy(&parts);
  return 0;
}

/* ------------------------------------------------------------------ */
/* timeline group                                                      */
/* ------------------------------------------------------------------ */

static int
case_timeline_sequence(void)
{
  struct chain_parts parts;
  struct mem_io io;
  nestegg * ctx = NULL;
  nestegg_packet * pkt = NULL;
  int status;

  chain_build(&parts, 0);
  TASK_CHECK(open_mem_chained(&ctx, &io, &parts.chain) == 0);

  /* All five packets in file order with the continuous timeline:
     member 1 base 0; the empty member 2 advances the base by 50 ms;
     member 3 local 5 ticks * 2 ms = 10 ms publishes at 170 + 10 = 180 ms. */
  TASK_CHECK(read_exact_sequence(ctx, 0, 4) == 0);

  status = nestegg_read_packet(ctx, &pkt);
  TASK_CHECK(status == 0);
  TASK_CHECK(pkt == NULL);

  /* Clean EOF is sticky. */
  status = nestegg_read_packet(ctx, &pkt);
  TASK_CHECK(status == 0);
  TASK_CHECK(pkt == NULL);

  nestegg_destroy(ctx);
  chain_destroy(&parts);
  return 0;
}

/* Unknown-length Segment middle member: it is terminated by member 3's
   EBML header, its one packet lands on the base contributed by member 1
   (120 ms), and its own 30 ms declared Duration shifts member 3's base to
   150 ms (so P4/P5 publish at 160 ms instead of the all-known chain's
   180 ms). */
static int
case_timeline_unknown_segment(void)
{
  struct buffer m1 = { 0 };
  struct buffer um = { 0 };
  struct buffer m3 = { 0 };
  struct buffer chain = { 0 };
  struct mem_io io;
  nestegg * ctx = NULL;
  nestegg_packet * pkt = NULL;
  struct pkt_expect e4 = expected[3];
  struct pkt_expect e5 = expected[4];
  unsigned char * data = NULL;
  size_t length = 0;
  int status;

  build_m1(&m1);
  build_unknown_middle(&um);
  build_m3(&m3, NULL);
  buf_put(&chain, m1.data, m1.length);
  buf_put(&chain, um.data, um.length);
  buf_put(&chain, m3.data, m3.length);

  TASK_CHECK(open_mem_chained(&ctx, &io, &chain) == 0);

  TASK_CHECK(read_exact_sequence(ctx, 0, 2) == 0);

  /* The unknown-length member's single packet: public track 0, local 0 ns
     plus member 1's declared 120 ms base. */
  TASK_CHECK(nestegg_read_packet(ctx, &pkt) == 1);
  TASK_CHECK(pkt != NULL);
  {
    unsigned int track = 999;
    uint64_t ts = 0;
    TASK_CHECK(nestegg_packet_track(pkt, &track) == 0);
    TASK_CHECK(track == 0);
    TASK_CHECK(nestegg_packet_tstamp(pkt, &ts) == 0);
    TASK_CHECK(ts == 120000000ULL);
    TASK_CHECK(nestegg_packet_data(pkt, 0, &data, &length) == 0);
    TASK_CHECK(length == 1);
    TASK_CHECK(data[0] == 0x77);
  }
  nestegg_free_packet(pkt);
  pkt = NULL;

  /* Member 3 follows the unknown Segment's next EBML header; its base now
     includes the unknown member's declared 30 ms Duration. */
  e4.tstamp = 160000000ULL;
  e5.tstamp = 160000000ULL;
  TASK_CHECK(nestegg_read_packet(ctx, &pkt) == 1);
  TASK_CHECK(pkt != NULL);
  if (check_packet(pkt, &e4) != 0) {
    nestegg_free_packet(pkt);
    nestegg_destroy(ctx);
    buf_destroy(&m1); buf_destroy(&um); buf_destroy(&m3); buf_destroy(&chain);
    return 1;
  }
  nestegg_free_packet(pkt);
  pkt = NULL;

  TASK_CHECK(nestegg_read_packet(ctx, &pkt) == 1);
  TASK_CHECK(pkt != NULL);
  if (check_packet(pkt, &e5) != 0) {
    nestegg_free_packet(pkt);
    nestegg_destroy(ctx);
    buf_destroy(&m1); buf_destroy(&um); buf_destroy(&m3); buf_destroy(&chain);
    return 1;
  }
  nestegg_free_packet(pkt);
  pkt = NULL;

  status = nestegg_read_packet(ctx, &pkt);
  TASK_CHECK(status == 0);
  TASK_CHECK(pkt == NULL);

  nestegg_destroy(ctx);
  buf_destroy(&m1);
  buf_destroy(&um);
  buf_destroy(&m3);
  buf_destroy(&chain);
  return 0;
}

/* ------------------------------------------------------------------ */
/* recovery group                                                      */
/* ------------------------------------------------------------------ */

static int
case_recovery_io_fault_reset(void)
{
  struct chain_parts parts;
  struct fault_io io;
  nestegg * ctx = NULL;
  nestegg_packet * pkt = NULL;
  int status;
  unsigned int i;

  chain_build(&parts, 0);
  TASK_CHECK(open_fault_chained(&ctx, &io, &parts.chain,
                                parts.layout.p4_in_chain) == 0);

  /* Deliver member 1's packets before arming the one-shot fault. */
  TASK_CHECK(read_exact_sequence(ctx, 0, 2) == 0);

  io.armed = 1;
  status = nestegg_read_packet(ctx, &pkt);
  TASK_CHECK(status == -1);
  TASK_CHECK(pkt == NULL);
  TASK_CHECK(io.fired == 1);
  TASK_CHECK(io.fired_at == parts.layout.p4_in_chain);

  /* reset restores the call-start position and member identity/base; the
     one-shot fault is spent, so the retry must reproduce the fault-free
     tail packet by packet. */
  TASK_CHECK(nestegg_read_reset(ctx) == 0);

  for (i = 3; i <= 4; ++i) {
    pkt = NULL;
    status = nestegg_read_packet(ctx, &pkt);
    TASK_CHECK(status == 1);
    TASK_CHECK(pkt != NULL);
    if (check_packet(pkt, &expected[i]) != 0) {
      nestegg_free_packet(pkt);
      nestegg_destroy(ctx);
      chain_destroy(&parts);
      return 1;
    }
    nestegg_free_packet(pkt);
  }

  status = nestegg_read_packet(ctx, &pkt);
  TASK_CHECK(status == 0);
  TASK_CHECK(pkt == NULL);

  nestegg_destroy(ctx);
  chain_destroy(&parts);
  return 0;
}

static int
case_recovery_incompatible_second(void)
{
  struct chain_parts parts;
  struct mem_io io;
  nestegg * ctx = NULL;
  nestegg_packet * pkt = NULL;
  int status;

  chain_build(&parts, 1);   /* member 2 video codec is V_VP9 */
  TASK_CHECK(open_mem_chained(&ctx, &io, &parts.chain) == 0);

  /* Member 1's packets are all delivered before the bad header is seen. */
  TASK_CHECK(read_exact_sequence(ctx, 0, 2) == 0);

  status = nestegg_read_packet(ctx, &pkt);
  TASK_CHECK(status == -1);
  TASK_CHECK(pkt == NULL);

  /* The failed call rolled its saved state back to member 1's boundary;
     reset succeeds and the deterministic incompatibility still errors. */
  TASK_CHECK(nestegg_read_reset(ctx) == 0);
  status = nestegg_read_packet(ctx, &pkt);
  TASK_CHECK(status == -1);
  TASK_CHECK(pkt == NULL);

  nestegg_destroy(ctx);
  chain_destroy(&parts);
  return 0;
}

static int
case_recovery_truncated_boundary(void)
{
  struct chain_parts parts;
  struct buffer trunc = { 0 };
  struct mem_io io;
  nestegg * ctx = NULL;
  nestegg_packet * pkt = NULL;
  int status;

  chain_build(&parts, 0);

  /* Complete member 1 followed by only the first four bytes (the EBML id)
     of member 2: the boundary header is truncated. */
  buf_put(&trunc, parts.m1.data, parts.m1.length);
  buf_put(&trunc, parts.m2.data, 4);

  TASK_CHECK(open_mem_chained(&ctx, &io, &trunc) == 0);
  TASK_CHECK(read_exact_sequence(ctx, 0, 2) == 0);

  status = nestegg_read_packet(ctx, &pkt);
  TASK_CHECK(status == -1);
  TASK_CHECK(pkt == NULL);

  nestegg_destroy(ctx);
  buf_destroy(&trunc);
  chain_destroy(&parts);
  return 0;
}

static int
case_recovery_held_packet(void)
{
  struct chain_parts parts;
  struct mem_io io;
  nestegg * ctx = NULL;
  nestegg_packet * held = NULL;
  nestegg_packet * pkt = NULL;
  unsigned char * data = NULL;
  size_t length = 0;
  unsigned int held_track = 999;
  int status;

  chain_build(&parts, 0);
  TASK_CHECK(open_mem_chained(&ctx, &io, &parts.chain) == 0);

  /* Keep member 1's first packet while reading every later member. */
  TASK_CHECK(nestegg_read_packet(ctx, &held) == 1);
  TASK_CHECK(held != NULL);
  TASK_CHECK(nestegg_packet_data(held, 0, &data, &length) == 0);
  TASK_CHECK(length == 2);
  TASK_CHECK(memcmp(data, expected[0].frame_data[0], 2) == 0);

  TASK_CHECK(read_exact_sequence(ctx, 1, 4) == 0);

  status = nestegg_read_packet(ctx, &pkt);
  TASK_CHECK(status == 0);
  TASK_CHECK(pkt == NULL);

  /* The held packet's payload is still intact after crossing members. */
  TASK_CHECK(nestegg_packet_data(held, 0, &data, &length) == 0);
  TASK_CHECK(length == 2);
  TASK_CHECK(memcmp(data, expected[0].frame_data[0], 2) == 0);

  /* Destroying the context must not invalidate the caller-owned packet. */
  nestegg_destroy(ctx);
  ctx = NULL;

  TASK_CHECK(nestegg_packet_track(held, &held_track) == 0);
  TASK_CHECK(held_track == 0);
  TASK_CHECK(nestegg_packet_data(held, 0, &data, &length) == 0);
  TASK_CHECK(length == 2);
  TASK_CHECK(data[0] == 0x10 && data[1] == 0x01);
  nestegg_free_packet(held);

  chain_destroy(&parts);
  return 0;
}

const struct task_case task_cases[] = {
  { "identity", "track_identity_and_legacy_entry", case_identity_metadata },
  { "timeline", "continuous_timeline_lacing_blockgroup", case_timeline_sequence },
  { "timeline", "unknown_length_segment_boundary", case_timeline_unknown_segment },
  { "recovery", "one_shot_io_fault_read_reset", case_recovery_io_fault_reset },
  { "recovery", "incompatible_second_member", case_recovery_incompatible_second },
  { "recovery", "truncated_boundary_header", case_recovery_truncated_boundary },
  { "recovery", "held_packet_survives_context_destroy",
    case_recovery_held_packet }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
