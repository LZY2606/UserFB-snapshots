/*
 * Copyright © 2026 Mozilla Foundation
 *
 * This program is made available under an ISC-style license.  See the
 * accompanying file LICENSE for details.
 */
#include "nestegg/nestegg_opus.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Regular Opus framing per RFC 6716 section 3.  Only the packet structure
   is parsed; compressed frame bodies are carried through byte-for-byte and
   no entropy decoding is performed. */

#define OPUS_MAX_FRAME_BYTES 1275   /* Largest compressed frame body. */
#define OPUS_MAX_PACKET_SAMPLES 5760 /* 120 ms at 48 kHz. */
#define OPUS_MAX_FRAMES 48          /* 120 ms of 2.5 ms frames. */
#define OPUS_TOC_CONFIG_MASK 0xfc   /* Configuration and stereo bits. */

/* Decoded samples per frame at 48 kHz, indexed by the TOC configuration. */
static const uint32_t opus_config_samples[32] = {
  480, 960, 1920, 2880, /*  0- 3: SILK NB 10/20/40/60 ms */
  480, 960, 1920, 2880, /*  4- 7: SILK MB 10/20/40/60 ms */
  480, 960, 1920, 2880, /*  8-11: SILK WB 10/20/40/60 ms */
  480, 960,             /* 12-13: Hybrid SWB 10/20 ms */
  480, 960,             /* 14-15: Hybrid FB 10/20 ms */
  120, 240, 480, 960,   /* 16-19: CELT NB 2.5/5/10/20 ms */
  120, 240, 480, 960,   /* 20-23: CELT WB 2.5/5/10/20 ms */
  120, 240, 480, 960,   /* 24-27: CELT SWB 2.5/5/10/20 ms */
  120, 240, 480, 960    /* 28-31: CELT FB 2.5/5/10/20 ms */
};

/* One compressed frame parsed out of a source packet.  The trim fields
   describe the inaudible leading/trailing samples produced by applying
   the source BlockGroup's DiscardPadding to the whole laced group. */
struct opus_source_frame {
  unsigned char const * data; /* Borrowed from the held nestegg_packet. */
  uint32_t length;            /* Compressed body bytes. */
  uint32_t samples;           /* Decoded 48 kHz samples per channel. */
  uint32_t trim_start;        /* Inaudible leading samples. */
  uint32_t trim_end;          /* Inaudible trailing samples. */
  unsigned char toc;          /* TOC byte of the containing Opus packet. */
};

struct nestegg_opus_reader {
  nestegg * ctx; /* Borrowed. */
  unsigned int track;
  uint32_t max_samples;
  uint64_t codec_delay_ns;

  /* At most one source nestegg_packet is held at a time; the descriptor
     table is proportional to that packet's frame count. */
  nestegg_packet * packet;
  struct opus_source_frame * frames;
  size_t frame_count;
  size_t frame_pos;
  int64_t packet_base_ns;      /* packet tstamp - CodecDelay */
  uint64_t packet_next_offset; /* sample offset of frames[frame_pos] */

  /* One output payload being assembled.  Frame bodies are copied in so the
     source packet can be released before the output is flushed. */
  unsigned char * assembly_data;
  size_t assembly_size;
  size_t assembly_capacity;
  uint32_t assembly_offsets[OPUS_MAX_FRAMES];
  uint32_t assembly_lengths[OPUS_MAX_FRAMES];
  unsigned int assembly_frames;
  uint32_t assembly_decoded;
  uint32_t assembly_trim_start;
  uint32_t assembly_trim_end;
  int64_t assembly_base_ns;
  uint64_t assembly_offset_samples;
  unsigned char assembly_toc; /* config and stereo bits only */
  int assembly_active;

  int eof;
  int error;
};

/* Read an RFC 6716 variable frame length: one byte for 0..251, else two
   bytes with length 4 * second + first (252..1275). */
static int
opus_read_length(unsigned char const * data, size_t length, uint32_t * value,
                 size_t * used)
{
  if (length < 1)
    return -1;
  if (data[0] < 252) {
    *value = data[0];
    *used = 1;
    return 0;
  }
  if (length < 2)
    return -1;
  *value = 4u * data[1] + data[0];
  *used = 2;
  return 0;
}

/* Split one Opus packet into its compressed frames.  On success returns 0
   and fills toc_out, frame_samples (per frame), and the frame_data /
   frame_length arrays (capacity OPUS_MAX_FRAMES) with pointers into data. */
static int
opus_split_packet(unsigned char const * data, size_t length,
                  unsigned char * toc_out, uint32_t * frame_samples,
                  unsigned char const ** frame_data, uint32_t * frame_length,
                  unsigned int * frame_count)
{
  unsigned char toc;
  unsigned int code, count, i;
  uint32_t samples;
  size_t pos, end;

  if (!data || length < 1)
    return -1;

  toc = data[0];
  code = toc & 3;
  samples = opus_config_samples[toc >> 3];
  pos = 1;
  end = length;

  switch (code) {
  case 0: /* One frame: the rest of the packet. */
    count = 1;
    frame_data[0] = data + 1;
    frame_length[0] = (uint32_t) (end - 1);
    break;
  case 1: /* Two equal-size frames. */
    count = 2;
    if ((end - 1) % 2)
      return -1;
    frame_length[0] = frame_length[1] = (uint32_t) ((end - 1) / 2);
    frame_data[0] = data + 1;
    frame_data[1] = data + 1 + frame_length[0];
    break;
  case 2: { /* Two frames, first length coded explicitly. */
    uint32_t first;
    size_t used;
    count = 2;
    if (opus_read_length(data + pos, end - pos, &first, &used) != 0)
      return -1;
    pos += used;
    if (first > end - pos)
      return -1;
    frame_length[0] = first;
    frame_length[1] = (uint32_t) (end - pos - first);
    frame_data[0] = data + pos;
    frame_data[1] = data + pos + first;
    break;
  }
  case 3: { /* Frame count byte, optional padding, optional VBR lengths. */
    unsigned char ch;
    int vbr, has_padding;
    uint64_t padding = 0;

    if (end - pos < 1)
      return -1;
    ch = data[pos++];
    vbr = (ch & 0x80) != 0;
    has_padding = (ch & 0x40) != 0;
    count = ch & 0x3f;
    if (count < 1 || count > OPUS_MAX_FRAMES)
      return -1;

    if (has_padding) {
      unsigned int p;
      do {
        if (end - pos < 1)
          return -1;
        p = data[pos++];
        padding += p == 255 ? 254 : p;
      } while (p == 255);
      if (padding > end - pos)
        return -1;
      end -= (size_t) padding;
    }

    if (vbr) {
      uint64_t total = 0;
      size_t offset;
      for (i = 0; i + 1 < count; ++i) {
        uint32_t frame_len;
        size_t used;
        if (opus_read_length(data + pos, end - pos, &frame_len, &used) != 0)
          return -1;
        pos += used;
        frame_length[i] = frame_len;
        total += frame_len;
        if (total > end - pos)
          return -1;
      }
      frame_length[count - 1] = (uint32_t) (end - pos - total);
      offset = pos;
      for (i = 0; i < count; ++i) {
        frame_data[i] = data + offset;
        offset += frame_length[i];
      }
    } else {
      size_t body = end - pos;
      if (body % count)
        return -1;
      for (i = 0; i < count; ++i) {
        frame_length[i] = (uint32_t) (body / count);
        frame_data[i] = data + pos + (size_t) i * frame_length[i];
      }
    }
    break;
  }
  default:
    return -1;
  }

  /* A compressed frame body is at most 1275 bytes. */
  for (i = 0; i < count; ++i)
    if (frame_length[i] > OPUS_MAX_FRAME_BYTES)
      return -1;

  /* One Opus packet never decodes to more than 120 ms. */
  if ((uint64_t) count * samples > OPUS_MAX_PACKET_SAMPLES)
    return -1;

  *toc_out = toc;
  *frame_samples = samples;
  *frame_count = count;
  return 0;
}

/* Exact rational sample-clock comparison: is
   ns_a + samples_a / 48000 s == ns_b + samples_b / 48000 s?
   Overflows are treated as "not equal" (a time discontinuity). */
static int
opus_positions_equal(int64_t ns_a, uint64_t samples_a,
                     int64_t ns_b, uint64_t samples_b)
{
  int64_t dns, lhs, rhs;

  if (samples_a > INT64_MAX || samples_b > INT64_MAX)
    return 0;

  /* dns = ns_a - ns_b, checked. */
  if (ns_b > 0 ? ns_a < INT64_MIN + ns_b : ns_a > INT64_MAX + ns_b)
    return 0;
  dns = ns_a - ns_b;

  /* lhs = dns * 48000, checked. */
  if (dns > INT64_MAX / 48000 || dns < INT64_MIN / 48000)
    return 0;
  lhs = dns * 48000;

  /* rhs = (samples_b - samples_a) * 1e9; sample offsets are bounded by a
     single source packet's duration, so this cannot overflow. */
  rhs = ((int64_t) samples_b - (int64_t) samples_a) * INT64_C(1000000000);

  return lhs == rhs;
}

/* ceil(ns * 48000 / 1e9) == ceil(ns * 3 / 62500), overflow checked. */
static int
opus_ns_to_samples_ceil(uint64_t ns, uint64_t * samples)
{
  if (ns > (UINT64_MAX - 62499) / 3)
    return -1;
  *samples = (ns * 3 + 62499) / 62500;
  return 0;
}

static void
opus_reader_drop_packet(nestegg_opus_reader * reader)
{
  if (reader->packet)
    nestegg_free_packet(reader->packet);
  reader->packet = NULL;
  free(reader->frames);
  reader->frames = NULL;
  reader->frame_count = 0;
  reader->frame_pos = 0;
  reader->packet_next_offset = 0;
}

static void
opus_reader_drop_assembly(nestegg_opus_reader * reader)
{
  reader->assembly_active = 0;
  reader->assembly_frames = 0;
  reader->assembly_size = 0;
  reader->assembly_decoded = 0;
  reader->assembly_trim_start = 0;
  reader->assembly_trim_end = 0;
}

/* Adopt pkt as the reader's current source packet: split every lace into
   compressed frames, total the group's decoded samples, then distribute
   the BlockGroup DiscardPadding over the group's frames. */
static int
opus_reader_adopt(nestegg_opus_reader * reader, nestegg_packet * pkt)
{
  uint64_t tstamp;
  uint64_t total_samples = 0;
  uint64_t head_trim = 0, tail_trim = 0;
  uint64_t offset;
  unsigned int lace_count, lace;
  size_t count = 0, capacity = 0, i;
  struct opus_source_frame * frames = NULL;
  int64_t padding;

  if (nestegg_packet_tstamp(pkt, &tstamp) != 0)
    return -1;
  if (nestegg_packet_count(pkt, &lace_count) != 0 || lace_count < 1)
    return -1;

  for (lace = 0; lace < lace_count; ++lace) {
    unsigned char * data;
    size_t length;
    unsigned char toc;
    uint32_t frame_samples;
    unsigned char const * frame_data[OPUS_MAX_FRAMES];
    uint32_t frame_length[OPUS_MAX_FRAMES];
    unsigned int frame_count, f;

    if (nestegg_packet_data(pkt, lace, &data, &length) != 0)
      goto fail;
    if (opus_split_packet(data, length, &toc, &frame_samples, frame_data,
                          frame_length, &frame_count) != 0)
      goto fail;

    for (f = 0; f < frame_count; ++f) {
      struct opus_source_frame * grown;
      if (count == capacity) {
        size_t new_capacity = capacity ? capacity * 2 : 16;
        if (new_capacity > (size_t) -1 / sizeof(*frames))
          goto fail;
        grown = realloc(frames, new_capacity * sizeof(*frames));
        if (!grown)
          goto fail;
        frames = grown;
        capacity = new_capacity;
      }
      frames[count].data = frame_data[f];
      frames[count].length = frame_length[f];
      frames[count].samples = frame_samples;
      frames[count].trim_start = 0;
      frames[count].trim_end = 0;
      frames[count].toc = toc;
      ++count;
      total_samples += frame_samples;
    }
  }

  /* DiscardPadding applies to the complete laced group: a positive value
     trims the tail, a negative value trims the head. */
  if (nestegg_packet_discard_padding(pkt, &padding) == 0 && padding != 0) {
    uint64_t magnitude;
    uint64_t trim;
    magnitude = padding < 0 ? (uint64_t) (-(padding + 1)) + 1
                            : (uint64_t) padding;
    if (opus_ns_to_samples_ceil(magnitude, &trim) != 0)
      goto fail;
    if (trim > total_samples)
      goto fail;
    if (padding > 0)
      tail_trim = trim;
    else
      head_trim = trim;
  }

  /* Distribute the audible interval [head_trim, total - tail_trim) over
     the frames; each frame keeps one contiguous inaudible lead and trail. */
  offset = 0;
  for (i = 0; i < count; ++i) {
    uint64_t duration = frames[i].samples;
    uint64_t end = total_samples - tail_trim;
    uint64_t lo = offset > head_trim ? offset : head_trim;
    uint64_t hi = offset + duration < end ? offset + duration : end;
    uint64_t lead = lo > offset ? lo - offset : 0;
    uint64_t trail = offset + duration > hi ? offset + duration - hi : 0;
    if (lead >= duration) {
      lead = duration;
      trail = 0;
    } else if (trail > duration - lead) {
      trail = duration - lead;
    }
    frames[i].trim_start = (uint32_t) lead;
    frames[i].trim_end = (uint32_t) trail;
    offset += duration;
  }

  /* base_ns = source block tstamp - CodecDelay, overflow checked. */
  if (tstamp > (uint64_t) INT64_MAX + reader->codec_delay_ns)
    goto fail;
  if (tstamp >= reader->codec_delay_ns)
    reader->packet_base_ns = (int64_t) (tstamp - reader->codec_delay_ns);
  else
    reader->packet_base_ns = -(int64_t) (reader->codec_delay_ns - tstamp);

  reader->packet = pkt;
  reader->frames = frames;
  reader->frame_count = count;
  reader->frame_pos = 0;
  reader->packet_next_offset = 0;
  return 0;

fail:
  free(frames);
  return -1;
}

/* Advance to the next source packet for the selected track, skipping
   packets of other tracks.  Returns 1 when a packet is ready, 0 at end of
   stream, -1 on error. */
static int
opus_reader_fill(nestegg_opus_reader * reader)
{
  for (;;) {
    nestegg_packet * pkt = NULL;
    unsigned int track;
    int r = nestegg_read_packet(reader->ctx, &pkt);
    if (r != 1)
      return r;
    if (nestegg_packet_track(pkt, &track) != 0) {
      nestegg_free_packet(pkt);
      return -1;
    }
    if (track != reader->track) {
      nestegg_free_packet(pkt);
      continue;
    }
    if (opus_reader_adopt(reader, pkt) != 0) {
      nestegg_free_packet(pkt);
      return -1;
    }
    return 1;
  }
}

/* May frame f (toc/config already known) be appended to the current
   assembly without violating the packing rules? */
static int
opus_assembly_accepts(nestegg_opus_reader * reader,
                      struct opus_source_frame const * f,
                      int64_t base_ns, uint64_t offset_samples)
{
  uint32_t assembly_audible;
  int frame_audible;

  if ((f->toc & OPUS_TOC_CONFIG_MASK) != reader->assembly_toc)
    return 0;

  if (!opus_positions_equal(reader->assembly_base_ns,
                            reader->assembly_offset_samples +
                              reader->assembly_decoded,
                            base_ns, offset_samples))
    return 0;

  if (reader->assembly_decoded + f->samples > reader->max_samples)
    return 0;

  /* The audible window of one output packet is a single contiguous range,
     so trimmed samples may only be sandwiched between audible ones if the
     assembly is flushed first. */
  assembly_audible = reader->assembly_decoded - reader->assembly_trim_start -
                     reader->assembly_trim_end;
  frame_audible = f->trim_start + f->trim_end < f->samples;
  if (assembly_audible > 0 && frame_audible &&
      (reader->assembly_trim_end > 0 || f->trim_start > 0))
    return 0;

  return 1;
}

static int
opus_assembly_append(nestegg_opus_reader * reader,
                     struct opus_source_frame const * f,
                     int64_t base_ns, uint64_t offset_samples)
{
  uint32_t previous_decoded;
  uint32_t previous_audible;
  int frame_audible;
  unsigned char * grown;
  size_t needed;

  if (!reader->assembly_active) {
    reader->assembly_active = 1;
    reader->assembly_toc = f->toc & OPUS_TOC_CONFIG_MASK;
    reader->assembly_base_ns = base_ns;
    reader->assembly_offset_samples = offset_samples;
    reader->assembly_frames = 0;
    reader->assembly_decoded = 0;
    reader->assembly_trim_start = 0;
    reader->assembly_trim_end = 0;
    reader->assembly_size = 0;
  }

  if (reader->assembly_frames >= OPUS_MAX_FRAMES)
    return -1;

  needed = reader->assembly_size + f->length;
  if (needed > reader->assembly_capacity) {
    size_t new_capacity = reader->assembly_capacity
                            ? reader->assembly_capacity : 1024;
    while (new_capacity < needed) {
      if (new_capacity > (size_t) -1 / 2) {
        new_capacity = needed;
        break;
      }
      new_capacity *= 2;
    }
    grown = realloc(reader->assembly_data, new_capacity);
    if (!grown)
      return -1;
    reader->assembly_data = grown;
    reader->assembly_capacity = new_capacity;
  }
  memcpy(reader->assembly_data + reader->assembly_size, f->data, f->length);
  reader->assembly_offsets[reader->assembly_frames] =
    (uint32_t) reader->assembly_size;
  reader->assembly_lengths[reader->assembly_frames] = f->length;
  ++reader->assembly_frames;
  reader->assembly_size = needed;

  previous_decoded = reader->assembly_decoded;
  previous_audible = previous_decoded - reader->assembly_trim_start -
                     reader->assembly_trim_end;
  frame_audible = f->trim_start + f->trim_end < f->samples;
  reader->assembly_decoded += f->samples;

  if (previous_audible == 0) {
    if (frame_audible) {
      reader->assembly_trim_start = previous_decoded + f->trim_start;
      reader->assembly_trim_end = f->trim_end;
    } else {
      /* Fully inaudible so far: normalize to a leading trim. */
      reader->assembly_trim_start = reader->assembly_decoded;
      reader->assembly_trim_end = 0;
    }
  } else if (frame_audible) {
    reader->assembly_trim_end = f->trim_end;
  } else {
    reader->assembly_trim_end += f->samples;
  }

  return 0;
}

/* Encode one RFC 6716 variable frame length; returns bytes written. */
static size_t
opus_write_length(unsigned char * out, uint32_t length)
{
  if (length < 252) {
    out[0] = (unsigned char) length;
    return 1;
  }
  out[0] = (unsigned char) (252 + (length & 3));
  out[1] = (unsigned char) ((length - out[0]) / 4);
  return 2;
}

static size_t
opus_length_size(uint32_t length)
{
  return length < 252 ? 1 : 2;
}

/* Flush the assembly as one freshly framed nestegg_opus_packet. */
static int
opus_assembly_flush(nestegg_opus_reader * reader, nestegg_opus_packet ** out)
{
  nestegg_opus_packet * pkt;
  unsigned int count = reader->assembly_frames;
  unsigned int code, i;
  int all_equal = 1;
  size_t overhead = 1, total, pos;

  if (count == 1) {
    code = 0;
  } else if (count == 2 &&
             reader->assembly_lengths[0] == reader->assembly_lengths[1]) {
    code = 1;
  } else if (count == 2) {
    code = 2;
  } else {
    code = 3;
  }

  if (code == 2)
    overhead += opus_length_size(reader->assembly_lengths[0]);
  if (code == 3) {
    ++overhead;
    for (i = 1; i < count; ++i)
      if (reader->assembly_lengths[i] != reader->assembly_lengths[0]) {
        all_equal = 0;
        break;
      }
    if (!all_equal)
      for (i = 0; i + 1 < count; ++i)
        overhead += opus_length_size(reader->assembly_lengths[i]);
  }

  total = overhead + reader->assembly_size;

  pkt = malloc(sizeof(*pkt));
  if (!pkt)
    return -1;
  pkt->data = malloc(total);
  if (!pkt->data) {
    free(pkt);
    return -1;
  }

  pos = 0;
  pkt->data[pos++] = reader->assembly_toc | code;
  if (code == 2)
    pos += opus_write_length(pkt->data + pos, reader->assembly_lengths[0]);
  if (code == 3) {
    pkt->data[pos++] = (unsigned char) (count | (all_equal ? 0 : 0x80));
    if (!all_equal)
      for (i = 0; i + 1 < count; ++i)
        pos += opus_write_length(pkt->data + pos, reader->assembly_lengths[i]);
  }
  memcpy(pkt->data + pos, reader->assembly_data, reader->assembly_size);
  pos += reader->assembly_size;

  pkt->length = pos;
  pkt->base_ns = reader->assembly_base_ns;
  pkt->offset_samples = reader->assembly_offset_samples;
  pkt->decoded_samples = reader->assembly_decoded;
  pkt->trim_start = reader->assembly_trim_start;
  pkt->trim_end = reader->assembly_trim_end;

  opus_reader_drop_assembly(reader);
  *out = pkt;
  return 0;
}

int
nestegg_opus_reader_create(nestegg_opus_reader ** reader, nestegg * context,
                           unsigned int track, uint32_t max_samples)
{
  nestegg_opus_reader * created;
  nestegg_audio_params params;
  unsigned char * head;
  size_t head_length;

  if (!reader)
    return -1;
  *reader = NULL;
  if (!context)
    return -1;

  if (max_samples < 120 || max_samples > OPUS_MAX_PACKET_SAMPLES ||
      max_samples % 120 != 0)
    return -1;

  if (nestegg_track_type(context, track) != NESTEGG_TRACK_AUDIO)
    return -1;
  if (nestegg_track_codec_id(context, track) != NESTEGG_CODEC_OPUS)
    return -1;
  /* Only tracks without ContentEncoding are supported. */
  if (nestegg_track_encoding(context, track) != NESTEGG_ENCODING_COMPRESSION)
    return -1;

  if (nestegg_track_codec_data(context, track, 0, &head, &head_length) != 0)
    return -1;
  /* OpusHead: magic, version 1, mono or stereo, mapping family 0.  The
     pre-skip field is deliberately not used: the track CodecDelay already
     accounts for it and must not be subtracted twice. */
  if (head_length < 19 || memcmp(head, "OpusHead", 8) != 0)
    return -1;
  if (head[8] != 1 || head[9] < 1 || head[9] > 2 || head[18] != 0)
    return -1;

  if (nestegg_track_audio_params(context, track, &params) != 0)
    return -1;
  if (params.codec_delay > INT64_MAX)
    return -1;

  created = calloc(1, sizeof(*created));
  if (!created)
    return -1;
  created->ctx = context;
  created->track = track;
  created->max_samples = max_samples;
  created->codec_delay_ns = params.codec_delay;

  *reader = created;
  return 0;
}

void
nestegg_opus_reader_destroy(nestegg_opus_reader * reader)
{
  if (!reader)
    return;
  opus_reader_drop_packet(reader);
  free(reader->assembly_data);
  free(reader);
}

int
nestegg_opus_reader_next(nestegg_opus_reader * reader,
                         nestegg_opus_packet ** packet)
{
  if (!packet)
    return -1;
  *packet = NULL;
  if (!reader)
    return -1;
  if (reader->error)
    return -1;
  if (reader->eof)
    return 0;

  for (;;) {
    struct opus_source_frame * frame;

    if (reader->frame_pos >= reader->frame_count) {
      int r;
      opus_reader_drop_packet(reader);
      r = opus_reader_fill(reader);
      if (r == 0) {
        reader->eof = 1;
        if (reader->assembly_active) {
          if (opus_assembly_flush(reader, packet) != 0)
            goto error;
          return 1;
        }
        return 0;
      }
      if (r < 0)
        goto error;
    }

    frame = &reader->frames[reader->frame_pos];

    /* A single frame longer than the limit can never be emitted. */
    if (frame->samples > reader->max_samples)
      goto error;

    if (reader->assembly_active &&
        !opus_assembly_accepts(reader, frame, reader->packet_base_ns,
                               reader->packet_next_offset)) {
      if (opus_assembly_flush(reader, packet) != 0)
        goto error;
      return 1;
    }

    if (opus_assembly_append(reader, frame, reader->packet_base_ns,
                             reader->packet_next_offset) != 0)
      goto error;
    reader->packet_next_offset += frame->samples;
    ++reader->frame_pos;
  }

error:
  /* Discard the unpublished assembly and enter the terminal error state;
     packets already delivered to the caller remain valid. */
  opus_reader_drop_packet(reader);
  opus_reader_drop_assembly(reader);
  reader->error = 1;
  *packet = NULL;
  return -1;
}

void
nestegg_free_opus_packet(nestegg_opus_packet * packet)
{
  if (!packet)
    return;
  free(packet->data);
  free(packet);
}
