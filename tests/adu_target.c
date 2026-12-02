/*
 * Regression tests for RFC 5219 ADU packetization and direct ADU
 * decoding.  All MPEG fixtures are synthesized here in C; no external
 * media files and no third-party libraries are used.
 */

#include "mad.h"
#include "adu.h"
#include "../task_support/check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* Bit writer                                                          */
/* ------------------------------------------------------------------ */

static void put_bits(unsigned char *p, unsigned *at,
		     unsigned n, unsigned value)
{
  while (n--) {
    unsigned char mask = (unsigned char) (1u << (7 - (*at % 8)));
    if ((value >> n) & 1u)
      p[*at / 8] |= mask;
    else
      p[*at / 8] &= (unsigned char) ~mask;
    ++*at;
  }
}

/* ------------------------------------------------------------------ */
/* Synthetic MPEG-1/2 Layer III stream builder                         */
/* ------------------------------------------------------------------ */

struct frame_spec {
  unsigned bitrate_index;
  int padding;
  unsigned back;			/* main_data_begin */
};

struct frame_meta {
  unsigned long frame_off;
  unsigned long frame_len;
  unsigned long prefix_len;
  unsigned long slot_start;		/* C_i on the slot axis */
  unsigned long slot_len;
  unsigned long body_start;		/* C_i - B_i */
  unsigned long body_end;
  unsigned back;
};

struct built_stream {
  int lsf;
  int nch;
  int protection;
  unsigned char *mp3;
  unsigned long mp3_len;
  unsigned char *tape;
  unsigned long tape_len;
  struct frame_meta *meta;
  unsigned nframes;
};

static unsigned long const mpeg1_rates[15] = {
  0, 32000, 40000, 48000, 56000, 64000, 80000, 96000, 112000,
  128000, 160000, 192000, 224000, 256000, 320000
};

static unsigned long const lsf_rates[15] = {
  0, 8000, 16000, 24000, 32000, 40000, 48000, 56000, 64000,
  80000, 96000, 112000, 128000, 144000, 160000
};

static void write_sideinfo(unsigned char *side, int lsf, int nch,
			   unsigned back, unsigned *out_bits)
{
  unsigned at = 0;
  unsigned ngr = lsf ? 1 : 2;
  unsigned gr, ch;

  put_bits(side, &at, lsf ? 8 : 9, back);
  put_bits(side, &at, lsf ? (nch == 1 ? 1 : 2)
			  : (nch == 1 ? 5 : 3), 0);
  if (!lsf)
    put_bits(side, &at, 4 * nch, 0);		/* scfsi */

  for (gr = 0; gr < ngr; ++gr) {
    for (ch = 0; ch < (unsigned) nch; ++ch) {
      put_bits(side, &at, 12, 3);		/* part2_3_length */
      put_bits(side, &at, 9, 1);		/* big_values */
      put_bits(side, &at, 8, ch ? 224 : 230);	/* global_gain */
      put_bits(side, &at, lsf ? 9 : 4, 0);	/* scalefac_compress */
      put_bits(side, &at, 1, 0);		/* window_switching */
      put_bits(side, &at, 5, 1);		/* table_select 0 */
      put_bits(side, &at, 5, 1);		/* table_select 1 */
      put_bits(side, &at, 5, 0);		/* table_select 2 */
      put_bits(side, &at, 4, 0);		/* region0_count */
      put_bits(side, &at, 3, 0);		/* region1_count */
      put_bits(side, &at, lsf ? 2 : 3, 0);	/* preflag/scale/count1 */
    }
  }

  *out_bits = at;
}

/* Compute the CRC word exactly as libmad validates it: the seed covers
   header bytes 2 and 3, then the side information; the resulting word is
   the value stored in the CRC field. */
static unsigned short make_crc(unsigned char const *frame,
			       unsigned char const *side,
			       unsigned si_bits)
{
  struct mad_bitptr ptr;
  unsigned short crc;

  mad_bit_init(&ptr, frame + 2);
  crc = mad_bit_crc(ptr, 16, 0xffff);
  mad_bit_init(&ptr, side);
  return mad_bit_crc(ptr, si_bits, crc);
}

static int build_stream(int lsf, int nch, int protection,
			struct frame_spec const *specs, unsigned nframes,
			struct built_stream *out)
{
  unsigned f;
  unsigned long total_frames = 0, total_slots = 0;
  unsigned long *frame_lens, *prefix_lens, *slot_lens;
  unsigned char *mp3, *tape;
  struct frame_meta *meta;

  frame_lens  = calloc(nframes, sizeof(*frame_lens));
  prefix_lens = calloc(nframes, sizeof(*prefix_lens));
  slot_lens   = calloc(nframes, sizeof(*slot_lens));
  meta        = calloc(nframes, sizeof(*meta));
  if (!frame_lens || !prefix_lens || !slot_lens || !meta) {
    free(frame_lens); free(prefix_lens); free(slot_lens); free(meta);
    return -1;
  }

  for (f = 0; f < nframes; ++f) {
    unsigned long rate, samplerate, si_len;
    int padding = specs[f].padding;

    rate = lsf ? lsf_rates[specs[f].bitrate_index]
	       : mpeg1_rates[specs[f].bitrate_index];
    samplerate = lsf ? 22050 : 44100;
    si_len = lsf ? (nch == 1 ? 9 : 17) : (nch == 1 ? 17 : 32);

    prefix_lens[f] = 4 + 2UL * protection + si_len;
    frame_lens[f] = (lsf ? 72UL * rate / samplerate
			 : 144UL * rate / samplerate) + padding;
    slot_lens[f] = frame_lens[f] - prefix_lens[f];

    TASK_CHECK(frame_lens[f] > prefix_lens[f]);
    total_frames += frame_lens[f];
    total_slots += slot_lens[f];
  }

  mp3 = calloc(total_frames + MAD_BUFFER_GUARD, 1);
  tape = malloc(total_slots);
  if (!mp3 || !tape) {
    free(mp3); free(tape);
    free(frame_lens); free(prefix_lens); free(slot_lens); free(meta);
    return -1;
  }

  /* explicit ancillary pattern over the whole slot axis */
  {
    unsigned long j;
    for (j = 0; j < total_slots; ++j)
      tape[j] = (unsigned char) (j * 41u + 7u);
  }

  /* first pass: compute geometry and write every frame's non-zero
     Huffman audio into the axis before any slot is snapshotted.  Body
     starts are non-decreasing, so these writes never collide. */
  {
    unsigned long slot_cursor = 0;
    unsigned f;

    for (f = 0; f < nframes; ++f) {
      unsigned long body_start, body_end;
      unsigned audio_at = 0, gr, ch;

      body_start = slot_cursor - specs[f].back;
      body_end = (f + 1 < nframes)
	? (slot_cursor + slot_lens[f]) - specs[f + 1].back
	: total_slots;

      TASK_CHECK(specs[f].back <= slot_cursor);
      TASK_CHECK(body_end >= body_start);

      /* 3 bits per granule/channel: Huffman code 01 plus a sign bit */
      for (gr = 0; gr < (lsf ? 1u : 2u); ++gr)
	for (ch = 0; ch < (unsigned) nch; ++ch) {
	  put_bits(tape + body_start, &audio_at, 2, 1);
	  put_bits(tape + body_start, &audio_at, 1, (f + gr + ch) & 1);
	}

      meta[f].frame_off  = 0;			/* filled in pass two */
      meta[f].frame_len  = frame_lens[f];
      meta[f].prefix_len = prefix_lens[f];
      meta[f].slot_start = slot_cursor;
      meta[f].slot_len   = slot_lens[f];
      meta[f].body_start = body_start;
      meta[f].body_end   = body_end;
      meta[f].back       = specs[f].back;

      slot_cursor += slot_lens[f];
    }

    TASK_CHECK(slot_cursor == total_slots);
  }

  /* second pass: headers, side information, CRC and slot snapshots */
  {
    unsigned long off = 0;
    unsigned f;

    for (f = 0; f < nframes; ++f) {
      unsigned char *p = mp3 + off;
      unsigned char *side;
      unsigned si_bits;

      p[0] = 0xff;
      p[1] = (unsigned char) (0xe0 | (lsf ? 0x12 : 0x1a) |
			      (protection ? 0 : 1));
      p[2] = (unsigned char) ((specs[f].bitrate_index << 4) |
			      (specs[f].padding << 1));
      p[3] = (unsigned char) (nch == 1 ? 0xc0 : 0x00);

      side = p + 4 + 2 * protection;
      write_sideinfo(side, lsf, nch, specs[f].back, &si_bits);
      TASK_CHECK(si_bits == (lsf ? (nch == 1 ? 72 : 136)
				 : (nch == 1 ? 136 : 256)));

      if (protection) {
	unsigned short crc = make_crc(p, side, si_bits);
	p[4] = (unsigned char) (crc >> 8);
	p[5] = (unsigned char) (crc & 0xff);
      }

      memcpy(p + prefix_lens[f],
	     tape + meta[f].slot_start, slot_lens[f]);

      meta[f].frame_off = off;
      off += frame_lens[f];
    }

    TASK_CHECK(off == total_frames);
  }

  out->lsf = lsf;
  out->nch = nch;
  out->protection = protection;
  out->mp3 = mp3;
  out->mp3_len = total_frames;
  out->tape = tape;
  out->tape_len = total_slots;
  out->meta = meta;
  out->nframes = nframes;

  free(frame_lens);
  free(prefix_lens);
  free(slot_lens);
  return 0;
}

static void free_built(struct built_stream *bs)
{
  free(bs->mp3);
  free(bs->tape);
  free(bs->meta);
  memset(bs, 0, sizeof(*bs));
}

/* ------------------------------------------------------------------ */
/* ADU collector                                                       */
/* ------------------------------------------------------------------ */

struct collected {
  unsigned char *bytes;
  unsigned long len, cap;
  unsigned long *offsets;
  unsigned long *lengths;
  unsigned count, cap_count;
  int fail_after;
  unsigned calls;
};

static void collector_init(struct collected *c, int fail_after)
{
  memset(c, 0, sizeof(*c));
  c->fail_after = fail_after;
}

static int collector_emit(void *user, unsigned char const *adu,
			  unsigned long length)
{
  struct collected *c = user;

  ++c->calls;
  if ((int) c->calls == c->fail_after)
    return 1;

  if (c->len + length > c->cap) {
    unsigned long ncap = c->cap ? c->cap * 2 : 4096;
    unsigned char *grown;
    while (ncap < c->len + length)
      ncap *= 2;
    grown = realloc(c->bytes, ncap);
    if (!grown)
      return 1;
    c->bytes = grown;
    c->cap = ncap;
  }
  if (c->count == c->cap_count) {
    unsigned ncap = c->cap_count ? c->cap_count * 2 : 16;
    unsigned long *o = realloc(c->offsets, ncap * sizeof(*o));
    unsigned long *l = realloc(c->lengths, ncap * sizeof(*l));
    if (!o || !l) {
      free(o); free(l);
      return 1;
    }
    c->offsets = o;
    c->lengths = l;
    c->cap_count = ncap;
  }

  c->offsets[c->count] = c->len;
  c->lengths[c->count] = length;
  memcpy(c->bytes + c->len, adu, length);
  c->len += length;
  ++c->count;
  return 0;
}

static void collector_free(struct collected *c)
{
  free(c->bytes);
  free(c->offsets);
  free(c->lengths);
  memset(c, 0, sizeof(*c));
}

static int feed_chunked(struct mad_adu_packer *pk,
			unsigned char const *data, unsigned long len,
			unsigned pattern)
{
  unsigned long off = 0;
  static unsigned char const chunks[] = { 1, 2, 3, 5, 7, 11, 13, 64, 100 };
  unsigned step = 0;

  while (off < len) {
    unsigned long n = chunks[(pattern + step) % (sizeof chunks)];
    if (n > len - off)
      n = len - off;
    if (mad_adu_packer_feed(pk, data + off, n) == -1)
      return -1;
    off += n;
    ++step;
  }
  return 0;
}

static int run_packer(struct built_stream const *bs, unsigned pattern,
		      int fail_after, struct collected *out)
{
  struct mad_adu_packer *pk;
  int rc = 0;

  collector_init(out, fail_after);
  pk = mad_adu_packer_new(collector_emit, out);
  TASK_CHECK(pk != 0);

  if (feed_chunked(pk, bs->mp3, bs->mp3_len, pattern) == -1)
    rc = -1;
  if (rc == 0 && mad_adu_packer_finish(pk) == -1)
    rc = -1;

  mad_adu_packer_free(pk);
  return rc;
}

/* Verify every emitted packet against independently computed intervals */
static int check_packets(struct built_stream const *bs,
			 struct collected const *c)
{
  unsigned f;
  int saw_reservoir = 0, saw_long = 0;

  TASK_CHECK(c->count == bs->nframes);
  TASK_CHECK(c->len > 0);

  for (f = 0; f < bs->nframes; ++f) {
    unsigned char const *adu = c->bytes + c->offsets[f];
    unsigned long body_len = bs->meta[f].body_end -
			     bs->meta[f].body_start;
    unsigned long expect_len = 2 + bs->meta[f].prefix_len + body_len;
    unsigned int mdb = ((unsigned) adu[0] << 2) | (adu[1] >> 6);

    TASK_CHECK(c->lengths[f] == expect_len);
    TASK_CHECK((adu[0] & 0x80) == 0);
    TASK_CHECK(mdb == bs->meta[f].back);

    /* header/CRC/side information byte-for-byte identical, sync intact */
    TASK_CHECK(memcmp(adu + 2, bs->mp3 + bs->meta[f].frame_off,
		      bs->meta[f].prefix_len) == 0);
    TASK_CHECK(adu[2] == 0xff);

    /* body taken from the exact expected slot-axis interval, ancillary
       bytes included */
    TASK_CHECK(memcmp(adu + 2 + bs->meta[f].prefix_len,
		      bs->tape + bs->meta[f].body_start,
		      body_len) == 0);

    if (bs->meta[f].back > 0)
      saw_reservoir = 1;
    if (body_len > bs->meta[f].slot_len)
      saw_long = 1;
  }

  TASK_CHECK(saw_reservoir);
  TASK_CHECK(saw_long);
  return 0;
}

/* ------------------------------------------------------------------ */
/* PCM capture                                                         */
/* ------------------------------------------------------------------ */

struct pcm_blob {
  int32_t *samples;
  unsigned long count;
  unsigned long cap;
  unsigned short channels;
};

static void pcm_init(struct pcm_blob *p)
{
  memset(p, 0, sizeof(*p));
}

static int pcm_append_synth(struct pcm_blob *p, struct mad_synth const *s)
{
  unsigned i, ch;
  unsigned long need;

  p->channels = s->pcm.channels;
  need = p->count + (unsigned long) s->pcm.length * s->pcm.channels;
  if (need > p->cap) {
    unsigned long ncap = p->cap ? p->cap * 2 : 4096;
    int32_t *grown;
    while (ncap < need)
      ncap *= 2;
    grown = realloc(p->samples, ncap * sizeof(*grown));
    if (!grown)
      return -1;
    p->samples = grown;
    p->cap = ncap;
  }

  for (i = 0; i < s->pcm.length; ++i)
    for (ch = 0; ch < s->pcm.channels; ++ch)
      p->samples[p->count++] = s->pcm.samples[ch][i];
  return 0;
}

static void pcm_free(struct pcm_blob *p)
{
  free(p->samples);
  memset(p, 0, sizeof(*p));
}

static int reference_decode(struct built_stream const *bs,
			    struct pcm_blob *pcm, int ignore_crc)
{
  struct mad_stream stream;
  struct mad_frame frame;
  struct mad_synth synth;
  unsigned frames = 0;

  mad_stream_init(&stream);
  mad_frame_init(&frame);
  mad_synth_init(&synth);
  if (ignore_crc)
    mad_stream_options(&stream, MAD_OPTION_IGNORECRC);

  /* guard bytes stay allocated and zeroed past the physical stream */
  mad_stream_buffer(&stream, bs->mp3,
		    bs->mp3_len + MAD_BUFFER_GUARD);

  while (frames < bs->nframes) {
    if (mad_frame_decode(&frame, &stream) == -1) {
      fprintf(stderr, "reference frame %u failed: %s\n", frames,
	      mad_stream_errorstr(&stream));
      mad_frame_finish(&frame);
      mad_stream_finish(&stream);
      return -1;
    }
    mad_synth_frame(&synth, &frame);
    if (pcm_append_synth(pcm, &synth) == -1) {
      mad_frame_finish(&frame);
      mad_stream_finish(&stream);
      return -1;
    }
    ++frames;
  }

  mad_frame_finish(&frame);
  mad_stream_finish(&stream);
  return 0;
}

static int adu_decode(struct collected const *c, struct pcm_blob *pcm,
		      int ignore_crc)
{
  struct mad_stream stream;
  struct mad_frame frame;
  struct mad_synth synth;
  unsigned f;

  mad_stream_init(&stream);
  mad_frame_init(&frame);
  mad_synth_init(&synth);
  if (ignore_crc)
    mad_stream_options(&stream, MAD_OPTION_IGNORECRC);

  for (f = 0; f < c->count; ++f) {
    if (mad_frame_decode_adu(&frame, &stream,
			     c->bytes + c->offsets[f],
			     c->lengths[f]) == -1) {
      fprintf(stderr, "adu frame %u failed: %s\n", f,
	      mad_stream_errorstr(&stream));
      mad_frame_finish(&frame);
      mad_stream_finish(&stream);
      return -1;
    }
    mad_synth_frame(&synth, &frame);
    if (pcm_append_synth(pcm, &synth) == -1) {
      mad_frame_finish(&frame);
      mad_stream_finish(&stream);
      return -1;
    }
  }

  mad_frame_finish(&frame);
  mad_stream_finish(&stream);
  return 0;
}

static int pcm_equal(struct pcm_blob const *a, struct pcm_blob const *b)
{
  unsigned long i;
  if (a->count != b->count || a->channels != b->channels)
    return 0;
  for (i = 0; i < a->count; ++i)
    if (a->samples[i] != b->samples[i])
      return 0;
  return 1;
}

static int pcm_has_signal(struct pcm_blob const *p)
{
  unsigned long i;
  int nonzero = 0;
  for (i = 0; i < p->count; ++i)
    if (p->samples[i] != 0)
      ++nonzero;
  return nonzero > 0;
}

static signed int scale16(mad_fixed_t sample)
{
  sample += (1L << (MAD_F_FRACBITS - 16));
  if (sample >= MAD_F_ONE)
    sample = MAD_F_ONE - 1;
  else if (sample < -MAD_F_ONE)
    sample = -MAD_F_ONE;
  return sample >> (MAD_F_FRACBITS + 1 - 16);
}

static int pcm_to_le16(struct pcm_blob const *p, unsigned char **out,
		       unsigned long *out_len)
{
  unsigned long i;
  unsigned char *buf = malloc(p->count * 2);
  if (!buf)
    return -1;
  for (i = 0; i < p->count; ++i) {
    signed int v = scale16(p->samples[i]);
    buf[2 * i] = (unsigned char) (v & 0xff);
    buf[2 * i + 1] = (unsigned char) ((v >> 8) & 0xff);
  }
  *out = buf;
  *out_len = p->count * 2;
  return 0;
}

/* ------------------------------------------------------------------ */
/* Shared fixtures                                                     */
/* ------------------------------------------------------------------ */

/* MPEG-1 stereo, VBR with padding, reservoir backs with a frame whose
   ADU body exceeds its own physical slot */
static struct frame_spec const mpeg1_specs[] = {
  { 8, 0, 0 }, { 9, 1, 150 }, { 10, 0, 300 }, { 8, 1, 100 },
  { 11, 0, 280 }, { 9, 0, 200 }, { 10, 1, 60 }
};

static struct frame_spec const mpeg1_mono_specs[] = {
  { 8, 0, 0 }, { 10, 1, 40 }, { 9, 0, 90 }, { 8, 0, 30 }
};

static struct frame_spec const lsf_stereo_specs[] = {
  { 8, 0, 0 }, { 9, 1, 60 }, { 10, 0, 120 }, { 8, 0, 20 },
  { 9, 0, 90 }
};

static struct frame_spec const lsf_mono_crc_specs[] = {
  { 8, 0, 0 }, { 9, 1, 30 }, { 10, 0, 55 }, { 8, 0, 10 }
};

static struct frame_spec const crc_specs[] = {
  { 8, 0, 0 }, { 9, 1, 120 }, { 10, 0, 240 }, { 8, 0, 80 }
};

/* ------------------------------------------------------------------ */
/* packetize group                                                     */
/* ------------------------------------------------------------------ */

static int case_packetize_mpeg1(void)
{
  struct built_stream bs;
  struct collected one, chunked;
  unsigned f;
  int rc;

  TASK_CHECK(build_stream(0, 2, 0, mpeg1_specs,
			  sizeof mpeg1_specs / sizeof *mpeg1_specs,
			  &bs) == 0);

  rc = run_packer(&bs, 0, 0, &one);
  TASK_CHECK(rc == 0);
  TASK_CHECK(check_packets(&bs, &one) == 0);

  /* uneven byte fragments must produce identical packets */
  rc = run_packer(&bs, 3, 0, &chunked);
  TASK_CHECK(rc == 0);
  TASK_CHECK(chunked.count == one.count);
  TASK_CHECK(chunked.len == one.len);
  TASK_CHECK(memcmp(chunked.bytes, one.bytes, one.len) == 0);

  /* packet count and ordering line up one-to-one with frame times */
  TASK_CHECK(one.count == bs.nframes);
  for (f = 1; f < one.count; ++f)
    TASK_CHECK(one.offsets[f] > one.offsets[f - 1]);

  collector_free(&one);
  collector_free(&chunked);
  free_built(&bs);
  return 0;
}

static int case_packetize_formats(void)
{
  struct built_stream streams[3];
  struct collected c;
  unsigned i;
  int ok = 1;

  TASK_CHECK(build_stream(0, 1, 0, mpeg1_mono_specs,
			  sizeof mpeg1_mono_specs /
			  sizeof *mpeg1_mono_specs, &streams[0]) == 0);
  TASK_CHECK(build_stream(1, 2, 0, lsf_stereo_specs,
			  sizeof lsf_stereo_specs /
			  sizeof *lsf_stereo_specs, &streams[1]) == 0);
  TASK_CHECK(build_stream(1, 1, 1, lsf_mono_crc_specs,
			  sizeof lsf_mono_crc_specs /
			  sizeof *lsf_mono_crc_specs, &streams[2]) == 0);

  for (i = 0; i < 3; ++i) {
    if (run_packer(&streams[i], i, 0, &c) != 0 ||
	check_packets(&streams[i], &c) != 0)
      ok = 0;
    collector_free(&c);
  }

  TASK_CHECK(ok);
  for (i = 0; i < 3; ++i)
    free_built(&streams[i]);
  return 0;
}

static int case_packetize_crc_and_prefixes(void)
{
  struct built_stream bs;
  struct collected c;
  unsigned f;

  TASK_CHECK(build_stream(0, 2, 1, crc_specs,
			  sizeof crc_specs / sizeof *crc_specs,
			  &bs) == 0);
  TASK_CHECK(run_packer(&bs, 2, 0, &c) == 0);
  TASK_CHECK(c.count == bs.nframes);

  for (f = 0; f < bs.nframes; ++f) {
    unsigned char const *adu = c.bytes + c.offsets[f];
    /* descriptor then 4 header bytes then 2 CRC bytes, all unchanged */
    TASK_CHECK(adu[2] == 0xff);
    TASK_CHECK(adu[3] == 0xfa);
    TASK_CHECK(memcmp(adu + 2, bs.mp3 + bs.meta[f].frame_off,
		      bs.meta[f].prefix_len) == 0);
    TASK_CHECK(bs.meta[f].prefix_len == 4 + 2 + 32);
  }

  collector_free(&c);
  free_built(&bs);
  return 0;
}

static int case_packetize_tail_bytewise(void)
{
  struct built_stream bs;
  struct mad_adu_packer *pk;
  struct collected c;
  unsigned long i;

  TASK_CHECK(build_stream(0, 2, 0, mpeg1_specs,
			  sizeof mpeg1_specs / sizeof *mpeg1_specs,
			  &bs) == 0);

  collector_init(&c, 0);
  pk = mad_adu_packer_new(collector_emit, &c);
  TASK_CHECK(pk != 0);

  /* strictly one byte at a time, including the final tail */
  for (i = 0; i < bs.mp3_len; ++i)
    TASK_CHECK(mad_adu_packer_feed(pk, bs.mp3 + i, 1) == 0);

  /* zero-length fragments never advance anything */
  TASK_CHECK(mad_adu_packer_feed(pk, bs.mp3, 0) == 0);
  TASK_CHECK(mad_adu_packer_finish(pk) == 0);
  TASK_CHECK(check_packets(&bs, &c) == 0);

  mad_adu_packer_free(pk);
  collector_free(&c);
  free_built(&bs);
  return 0;
}

static int case_packetize_lifecycle(void)
{
  struct built_stream bs;
  struct mad_adu_packer *pk;
  struct collected c;

  TASK_CHECK(build_stream(0, 2, 0, mpeg1_specs,
			  sizeof mpeg1_specs / sizeof *mpeg1_specs,
			  &bs) == 0);

  /* empty input finishes with no callback */
  collector_init(&c, 0);
  pk = mad_adu_packer_new(collector_emit, &c);
  TASK_CHECK(pk != 0);
  TASK_CHECK(mad_adu_packer_finish(pk) == 0);
  TASK_CHECK(c.calls == 0 && c.count == 0);
  TASK_CHECK(mad_adu_packer_feed(pk, bs.mp3, 1) == -1);	/* sealed */
  TASK_CHECK(mad_adu_packer_finish(pk) == 0);		/* idempotent */
  mad_adu_packer_free(pk);
  collector_free(&c);

  /* truncation: full frames plus a partial header is a failure */
  collector_init(&c, 0);
  pk = mad_adu_packer_new(collector_emit, &c);
  TASK_CHECK(pk != 0);
  TASK_CHECK(mad_adu_packer_feed(pk, bs.mp3, bs.mp3_len - 5) == 0);
  TASK_CHECK(mad_adu_packer_finish(pk) == -1);
  mad_adu_packer_free(pk);
  collector_free(&c);

  /* a truncated stream never delivers a half packet as success: the
     last complete frame waits for its successor, so one fewer packet
     than complete frames is delivered and finish reports the failure */
  collector_init(&c, 0);
  pk = mad_adu_packer_new(collector_emit, &c);
  TASK_CHECK(pk != 0);
  TASK_CHECK(mad_adu_packer_feed(pk, bs.mp3, bs.mp3_len - 1) == 0);
  TASK_CHECK(mad_adu_packer_finish(pk) == -1);
  TASK_CHECK(c.count == bs.nframes - 2);
  mad_adu_packer_free(pk);
  collector_free(&c);

  /* invalid headers fail rather than resyncing */
  {
    unsigned char garbage[8] = { 0x12, 0x34, 0x56, 0x78, 0x9a, 0, 0, 0 };
    collector_init(&c, 0);
    pk = mad_adu_packer_new(collector_emit, &c);
    TASK_CHECK(pk != 0);
    TASK_CHECK(mad_adu_packer_feed(pk, garbage, sizeof garbage) == -1);
    TASK_CHECK(mad_adu_packer_finish(pk) == -1);
    mad_adu_packer_free(pk);
    collector_free(&c);
  }

  /* unsupported: MPEG 2.5, Layer I, free format */
  {
    unsigned char bad[2][4] = {
      { 0xff, 0xe3, 0x90, 0x00 },		/* MPEG 2.5 */
      { 0xff, 0xfc, 0x90, 0x00 }		/* Layer I */
    };
    unsigned char freefmt[4] = { 0xff, 0xfb, 0x00, 0x00 };
    unsigned k;
    for (k = 0; k < 2; ++k) {
      collector_init(&c, 0);
      pk = mad_adu_packer_new(collector_emit, &c);
      TASK_CHECK(pk != 0);
      TASK_CHECK(mad_adu_packer_feed(pk, bad[k], 4) == -1);
      mad_adu_packer_free(pk);
      collector_free(&c);
    }
    collector_init(&c, 0);
    pk = mad_adu_packer_new(collector_emit, &c);
    TASK_CHECK(pk != 0);
    TASK_CHECK(mad_adu_packer_feed(pk, freefmt, 4) == -1);
    mad_adu_packer_free(pk);
    collector_free(&c);
  }

  /* first frame must carry main_data_begin == 0 */
  {
    unsigned long first_len = bs.meta[0].frame_len;
    unsigned long prefix = bs.meta[0].prefix_len;
    unsigned char *first = malloc(first_len);
    unsigned at = 0;
    TASK_CHECK(first != 0);
    memcpy(first, bs.mp3, first_len);
    /* side info starts after the header (no CRC in this fixture) */
    put_bits(first + 4, &at, 9, 5);	/* main_data_begin = 5 */
    TASK_CHECK(prefix > 4);
    collector_init(&c, 0);
    pk = mad_adu_packer_new(collector_emit, &c);
    TASK_CHECK(pk != 0);
    TASK_CHECK(mad_adu_packer_feed(pk, first, first_len) == -1);
    TASK_CHECK(c.calls == 0);
    TASK_CHECK(mad_adu_packer_finish(pk) == -1);
    mad_adu_packer_free(pk);
    collector_free(&c);
    free(first);
  }

  /* a part2_3_length that exceeds the frame's body interval is rejected
     rather than silently truncating audio */
  {
    unsigned char *broken = malloc(bs.mp3_len);
    unsigned side_bit;
    TASK_CHECK(broken != 0);
    memcpy(broken, bs.mp3, bs.mp3_len);
    /* MPEG-1 stereo side info: md_begin(9) + private(3) + scfsi(8) */
    side_bit = 9 + 3 + 8;
    put_bits(broken + bs.meta[1].frame_off + 4, &side_bit, 12, 4000);
    collector_init(&c, 0);
    pk = mad_adu_packer_new(collector_emit, &c);
    TASK_CHECK(pk != 0);
    TASK_CHECK(mad_adu_packer_feed(pk, broken, bs.mp3_len) == -1);
    mad_adu_packer_free(pk);
    collector_free(&c);
    free(broken);
  }

  /* callback failure terminates the instance permanently */
  collector_init(&c, 2);
  pk = mad_adu_packer_new(collector_emit, &c);
  TASK_CHECK(pk != 0);
  TASK_CHECK(mad_adu_packer_feed(pk, bs.mp3, bs.mp3_len) == -1);
  TASK_CHECK(c.calls == 2);
  TASK_CHECK(c.count == 1);
  TASK_CHECK(mad_adu_packer_feed(pk, bs.mp3, 1) == -1);
  TASK_CHECK(mad_adu_packer_finish(pk) == -1);
  TASK_CHECK(c.calls == 2);
  mad_adu_packer_free(pk);
  collector_free(&c);

  /* finish is idempotent and never delivers twice */
  collector_init(&c, 0);
  pk = mad_adu_packer_new(collector_emit, &c);
  TASK_CHECK(pk != 0);
  TASK_CHECK(mad_adu_packer_feed(pk, bs.mp3, bs.mp3_len) == 0);
  TASK_CHECK(mad_adu_packer_finish(pk) == 0);
  TASK_CHECK(c.count == bs.nframes);
  TASK_CHECK(mad_adu_packer_finish(pk) == 0);
  TASK_CHECK(c.count == bs.nframes);
  mad_adu_packer_free(pk);
  collector_free(&c);

  free_built(&bs);
  return 0;
}

/* ------------------------------------------------------------------ */
/* decode group                                                        */
/* ------------------------------------------------------------------ */

static int case_decode_matches_reference(void)
{
  struct built_stream bs;
  struct collected c;
  struct pcm_blob ref, got;

  TASK_CHECK(build_stream(0, 2, 0, mpeg1_specs,
			  sizeof mpeg1_specs / sizeof *mpeg1_specs,
			  &bs) == 0);
  TASK_CHECK(run_packer(&bs, 1, 0, &c) == 0);

  pcm_init(&ref);
  pcm_init(&got);
  TASK_CHECK(reference_decode(&bs, &ref, 0) == 0);
  TASK_CHECK(adu_decode(&c, &got, 0) == 0);
  TASK_CHECK(pcm_has_signal(&ref));
  TASK_CHECK(pcm_equal(&ref, &got));

  pcm_free(&ref);
  pcm_free(&got);
  collector_free(&c);
  free_built(&bs);
  return 0;
}

static int case_decode_formats(void)
{
  struct built_stream streams[3];
  struct pcm_blob ref, got;
  struct collected c;
  unsigned i;
  int ok = 1;

  TASK_CHECK(build_stream(0, 1, 0, mpeg1_mono_specs,
			  sizeof mpeg1_mono_specs /
			  sizeof *mpeg1_mono_specs, &streams[0]) == 0);
  TASK_CHECK(build_stream(1, 2, 0, lsf_stereo_specs,
			  sizeof lsf_stereo_specs /
			  sizeof *lsf_stereo_specs, &streams[1]) == 0);
  TASK_CHECK(build_stream(1, 1, 1, lsf_mono_crc_specs,
			  sizeof lsf_mono_crc_specs /
			  sizeof *lsf_mono_crc_specs, &streams[2]) == 0);

  for (i = 0; i < 3; ++i) {
    pcm_init(&ref);
    pcm_init(&got);
    if (run_packer(&streams[i], i, 0, &c) != 0 ||
	reference_decode(&streams[i], &ref, 0) != 0 ||
	adu_decode(&c, &got, 0) != 0 ||
	!pcm_equal(&ref, &got) || !pcm_has_signal(&got))
      ok = 0;
    pcm_free(&ref);
    pcm_free(&got);
    collector_free(&c);
  }

  TASK_CHECK(ok);
  for (i = 0; i < 3; ++i)
    free_built(&streams[i]);
  return 0;
}

static int case_decode_crc_options(void)
{
  struct built_stream bs;
  struct collected c;
  struct mad_stream stream;
  struct mad_frame frame;
  unsigned char *corrupt;
  unsigned long len;

  TASK_CHECK(build_stream(0, 2, 1, crc_specs,
			  sizeof crc_specs / sizeof *crc_specs,
			  &bs) == 0);
  TASK_CHECK(run_packer(&bs, 0, 0, &c) == 0);

  /* valid CRC stream decodes with default options */
  mad_stream_init(&stream);
  mad_frame_init(&frame);
  TASK_CHECK(mad_frame_decode_adu(&frame, &stream,
				  c.bytes + c.offsets[1],
				  c.lengths[1]) == 0);
  mad_frame_finish(&frame);
  mad_stream_finish(&stream);

  /* corrupt a side-information byte: CRC must fail, then be ignorable */
  len = c.lengths[1];
  corrupt = malloc(len);
  TASK_CHECK(corrupt != 0);
  memcpy(corrupt, c.bytes + c.offsets[1], len);
  corrupt[2 + 4 + 2] ^= 0x01;

  mad_stream_init(&stream);
  mad_frame_init(&frame);
  TASK_CHECK(mad_frame_decode_adu(&frame, &stream, corrupt, len) == -1);
  TASK_CHECK(stream.error == MAD_ERROR_BADCRC);
  mad_frame_finish(&frame);
  mad_stream_finish(&stream);

  mad_stream_init(&stream);
  mad_frame_init(&frame);
  mad_stream_options(&stream, MAD_OPTION_IGNORECRC);
  TASK_CHECK(mad_frame_decode_adu(&frame, &stream, corrupt, len) == 0);
  mad_frame_finish(&frame);
  mad_stream_finish(&stream);

  free(corrupt);
  collector_free(&c);
  free_built(&bs);
  return 0;
}

static int case_decode_orphan_and_errors(void)
{
  struct built_stream bs;
  struct collected c;
  struct mad_stream stream;
  struct mad_frame frame;
  struct mad_synth synth;
  unsigned f, reservoir = 0;
  unsigned char *copy;

  TASK_CHECK(build_stream(0, 2, 0, mpeg1_specs,
			  sizeof mpeg1_specs / sizeof *mpeg1_specs,
			  &bs) == 0);
  TASK_CHECK(run_packer(&bs, 0, 0, &c) == 0);

  for (f = 0; f < c.count; ++f) {
    unsigned int mdb = ((unsigned) c.bytes[c.offsets[f]] << 2) |
		       (c.bytes[c.offsets[f] + 1] >> 6);
    if (mdb > 0) {
      reservoir = f;
      break;
    }
  }
  TASK_CHECK(reservoir > 0);

  /* isolated packet with non-zero main_data_begin on a fresh, empty
     reservoir still decodes */
  mad_stream_init(&stream);
  mad_frame_init(&frame);
  mad_synth_init(&synth);
  TASK_CHECK(mad_frame_decode_adu(&frame, &stream,
				  c.bytes + c.offsets[reservoir],
				  c.lengths[reservoir]) == 0);
  mad_synth_frame(&synth, &frame);
  TASK_CHECK(synth.pcm.length == 1152);
  mad_frame_finish(&frame);
  mad_stream_finish(&stream);

  /* caller buffer is never modified */
  copy = malloc(c.lengths[reservoir]);
  TASK_CHECK(copy != 0);
  memcpy(copy, c.bytes + c.offsets[reservoir], c.lengths[reservoir]);
  mad_stream_init(&stream);
  mad_frame_init(&frame);
  TASK_CHECK(mad_frame_decode_adu(&frame, &stream, copy,
				  c.lengths[reservoir]) == 0);
  TASK_CHECK(memcmp(copy, c.bytes + c.offsets[reservoir],
		    c.lengths[reservoir]) == 0);
  mad_frame_finish(&frame);
  mad_stream_finish(&stream);
  free(copy);

  /* structural failures report honest errors */
  mad_stream_init(&stream);
  mad_frame_init(&frame);
  TASK_CHECK(mad_frame_decode_adu(&frame, &stream, 0, 10) == -1);
  TASK_CHECK(stream.error == MAD_ERROR_BUFPTR);
  mad_frame_finish(&frame);
  mad_stream_finish(&stream);

  {
    unsigned char tiny[1] = { 0 };
    mad_stream_init(&stream);
    mad_frame_init(&frame);
    TASK_CHECK(mad_frame_decode_adu(&frame, &stream, tiny, 1) == -1);
    TASK_CHECK(stream.error == MAD_ERROR_BUFLEN);
    mad_frame_finish(&frame);
    mad_stream_finish(&stream);
  }

  {
    unsigned char mbz[8] = { 0x80, 0, 0xff, 0xfb, 0x90, 0, 0, 0 };
    mad_stream_init(&stream);
    mad_frame_init(&frame);
    TASK_CHECK(mad_frame_decode_adu(&frame, &stream, mbz, sizeof mbz)
		== -1);
    TASK_CHECK(stream.error == MAD_ERROR_LOSTSYNC);
    mad_frame_finish(&frame);
    mad_stream_finish(&stream);
  }

  {
    /* cut inside the side information: even the smallest nine-byte LSF
       side info cannot fit, so this must fail as a bad frame length */
    unsigned char const *good_adu = c.bytes + c.offsets[reservoir];
    mad_stream_init(&stream);
    mad_frame_init(&frame);
    TASK_CHECK(mad_frame_decode_adu(&frame, &stream, good_adu, 12)
		== -1);
    TASK_CHECK(stream.error == MAD_ERROR_BADFRAMELEN);
    mad_frame_finish(&frame);
    mad_stream_finish(&stream);
  }

  collector_free(&c);
  free_built(&bs);
  return 0;
}

/* ------------------------------------------------------------------ */
/* lifecycle group                                                     */
/* ------------------------------------------------------------------ */

static int write_file(char const *path, unsigned char const *data,
		      unsigned long len)
{
  FILE *f = fopen(path, "wb");
  if (!f)
    return -1;
  if (len && fwrite(data, 1, len, f) != len) {
    fclose(f);
    return -1;
  }
  return fclose(f) == 0 ? 0 : -1;
}

static int read_file(char const *path, unsigned char **data,
		     unsigned long *len)
{
  FILE *f = fopen(path, "rb");
  unsigned long cap = 4096, n;
  unsigned char *buf;
  if (!f)
    return -1;
  buf = malloc(cap);
  if (!buf) {
    fclose(f);
    return -1;
  }
  *len = 0;
  for (;;) {
    if (*len == cap) {
      unsigned char *grown;
      cap *= 2;
      grown = realloc(buf, cap);
      if (!grown) {
	free(buf);
	fclose(f);
	return -1;
      }
      buf = grown;
    }
    n = fread(buf + *len, 1, cap - *len, f);
    *len += n;
    if (n == 0)
      break;
  }
  if (ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  *data = buf;
  return 0;
}

static int case_lifecycle_example(void)
{
  struct built_stream bs;
  struct pcm_blob ref;
  unsigned char *ref_le, *packed, *pcm;
  unsigned long ref_len, packed_len, pcm_len;
  char const *tmp = getenv("TMPDIR");
  char dir[512], mp3_path[600], adu_path[600], pcm_path[600], cmd[1600];
  int rc;

  if (!tmp || !*tmp)
    tmp = ".";
  snprintf(dir, sizeof dir, "%s/mad-adu-test-%ld", tmp, (long) getpid());
  snprintf(mp3_path, sizeof mp3_path, "%s/in.mp3", dir);
  snprintf(adu_path, sizeof adu_path, "%s/out.adu", dir);
  snprintf(pcm_path, sizeof pcm_path, "%s/out.pcm", dir);
  snprintf(cmd, sizeof cmd, "mkdir -p '%s'", dir);
  TASK_CHECK(system(cmd) == 0);

  TASK_CHECK(build_stream(0, 2, 0, mpeg1_specs,
			  sizeof mpeg1_specs / sizeof *mpeg1_specs,
			  &bs) == 0);
  TASK_CHECK(write_file(mp3_path, bs.mp3, bs.mp3_len) == 0);

  /* the example drives the same production interfaces */
  snprintf(cmd, sizeof cmd,
	   ".task-build/mad_adu_example pack '%s' '%s'",
	   mp3_path, adu_path);
  TASK_CHECK(system(cmd) == 0);

  snprintf(cmd, sizeof cmd,
	   ".task-build/mad_adu_example decode '%s' '%s'",
	   adu_path, pcm_path);
  TASK_CHECK(system(cmd) == 0);

  /* independent reference: physical decode plus the documented Q28
     rounding/clipping rule */
  pcm_init(&ref);
  TASK_CHECK(reference_decode(&bs, &ref, 0) == 0);
  TASK_CHECK(pcm_to_le16(&ref, &ref_le, &ref_len) == 0);

  TASK_CHECK(read_file(pcm_path, &pcm, &pcm_len) == 0);
  TASK_CHECK(pcm_len == ref_len);
  TASK_CHECK(memcmp(pcm, ref_le, ref_len) == 0);

  /* the packed file really is big-endian 32-bit length + ADU records,
     and those records decode through the production ADU entry point */
  TASK_CHECK(read_file(adu_path, &packed, &packed_len) == 0);
  {
    unsigned long off = 0;
    struct mad_stream stream;
    struct mad_frame frame;
    struct mad_synth synth;
    struct pcm_blob reread;
    unsigned records = 0;

    pcm_init(&reread);
    mad_stream_init(&stream);
    mad_frame_init(&frame);
    mad_synth_init(&synth);

    while (off < packed_len) {
      unsigned long adu_len;
      TASK_CHECK(packed_len - off >= 4);
      adu_len = ((unsigned long) packed[off] << 24) |
		((unsigned long) packed[off + 1] << 16) |
		((unsigned long) packed[off + 2] << 8) |
		((unsigned long) packed[off + 3]);
      off += 4;
      TASK_CHECK(adu_len <= packed_len - off);
      TASK_CHECK(mad_frame_decode_adu(&frame, &stream,
				      packed + off, adu_len) == 0);
      mad_synth_frame(&synth, &frame);
      TASK_CHECK(pcm_append_synth(&reread, &synth) == 0);
      off += adu_len;
      ++records;
    }

    TASK_CHECK(records == bs.nframes);
    TASK_CHECK(off == packed_len);
    TASK_CHECK(pcm_equal(&ref, &reread));

    mad_frame_finish(&frame);
    mad_stream_finish(&stream);
    pcm_free(&reread);
  }

  rc = 0;
  snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
  if (system(cmd) != 0)
    rc = -1;
  TASK_CHECK(rc == 0);

  free(ref_le);
  free(packed);
  free(pcm);
  pcm_free(&ref);
  free_built(&bs);
  return 0;
}

static int case_lifecycle_repeated_state(void)
{
  struct built_stream bs;
  struct collected c;
  struct mad_stream stream;
  struct mad_frame frame;
  struct mad_synth synth;
  struct pcm_blob ref, got;
  unsigned f;

  TASK_CHECK(build_stream(1, 2, 0, lsf_stereo_specs,
			  sizeof lsf_stereo_specs /
			  sizeof *lsf_stereo_specs, &bs) == 0);
  TASK_CHECK(run_packer(&bs, 4, 0, &c) == 0);

  pcm_init(&ref);
  pcm_init(&got);
  TASK_CHECK(reference_decode(&bs, &ref, 0) == 0);

  /* one long-lived frame/synth pair keeps the IMDCT overlap across
     consecutive ADU packets */
  mad_stream_init(&stream);
  mad_frame_init(&frame);
  mad_synth_init(&synth);
  for (f = 0; f < c.count; ++f) {
    TASK_CHECK(mad_frame_decode_adu(&frame, &stream,
				    c.bytes + c.offsets[f],
				    c.lengths[f]) == 0);
    mad_synth_frame(&synth, &frame);
    TASK_CHECK(pcm_append_synth(&got, &synth) == 0);
  }
  mad_frame_finish(&frame);
  mad_stream_finish(&stream);

  TASK_CHECK(got.channels == 2);
  TASK_CHECK(pcm_equal(&ref, &got));

  pcm_free(&ref);
  pcm_free(&got);
  collector_free(&c);
  free_built(&bs);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
  { "packetize", "mpeg1_stereo_intervals",	case_packetize_mpeg1 },
  { "packetize", "mpeg1_mono_mpeg2_stereo",	case_packetize_formats },
  { "packetize", "crc_prefix_bytes",		case_packetize_crc_and_prefixes },
  { "packetize", "bytewise_tail",		case_packetize_tail_bytewise },
  { "packetize", "lifecycle_and_failures",	case_packetize_lifecycle },

  { "decode", "pcm_matches_reference",		case_decode_matches_reference },
  { "decode", "mono_lsf_crc_formats",		case_decode_formats },
  { "decode", "crc_and_ignorecrc",		case_decode_crc_options },
  { "decode", "orphan_and_structural_errors",	case_decode_orphan_and_errors },

  { "lifecycle", "example_pack_decode",		case_lifecycle_example },
  { "lifecycle", "overlap_state_across_packets", case_lifecycle_repeated_state }
};

const size_t task_case_count =
  sizeof task_cases / sizeof task_cases[0];
