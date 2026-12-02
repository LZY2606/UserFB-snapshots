/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/*
 * Streaming MPEG-1/2 Layer III to ADU (RFC 5219 section 4.1) packetizer.
 *
 * The physical frames are stripped of their header/CRC/side-information
 * prefixes; the remaining main-data slots form one continuous byte axis.
 * Frame i owns the axis interval [C_i - B_i, C_{i+1} - B_{i+1}), where
 * C_i is the slot axis position of frame i's slot and B_i is its
 * main_data_begin.  Each emitted ADU carries the original frame prefix
 * unchanged, preceded by the two-byte ADU descriptor.
 */

# ifdef HAVE_CONFIG_H
#  include "config.h"
# endif

# include "global.h"

# include <stdlib.h>
# include <string.h>

# include "adu.h"

# define ADU_DESCRIPTOR_LEN	2
# define ADU_HEADER_LEN		4
# define ADU_MAX_PREFIX_LEN	(4 + 2 + 32)

struct adu_packer_header {
  int lsf;				/* MPEG-2 LSF extension */
  int protection;			/* CRC word present */
  int nch;				/* number of channels */
  unsigned int samplerate;		/* sampling frequency in Hz */
  unsigned long frame_len;		/* physical frame length */
  unsigned long prefix_len;		/* header + CRC + side information */
  unsigned int main_begin;		/* main_data_begin */
  unsigned int data_bits;		/* sum of part2_3_length */
};

struct adu_pending_frame {
  unsigned char prefix[ADU_MAX_PREFIX_LEN];
  unsigned long prefix_len;
  unsigned long start;			/* body start on the slot axis */
  unsigned int main_begin;
  unsigned int data_bits;
};

struct mad_adu_packer {
  mad_adu_emit_func emit;
  void *user;

  int failed;
  int finished;

  unsigned char *input;			/* unparsed byte fragment buffer */
  unsigned long input_len;
  unsigned long input_cap;

  unsigned char *axis;			/* retained main-data slot window */
  unsigned long axis_origin;		/* axis coordinate of axis[0] */
  unsigned long axis_len;
  unsigned long axis_cap;
  unsigned long axis_end;		/* total slot bytes seen */

  unsigned char *out;			/* assembled ADU scratch buffer */
  unsigned long out_cap;

  struct adu_pending_frame pending;
  int have_pending;

  int have_format;
  int lsf;
  unsigned int samplerate;
  int nch;
};

/* MPEG-1 Layer III bitrates, index 0/15 unused */
static
unsigned long const mpeg1_bitrate[15] = {
  0, 32000, 40000, 48000, 56000, 64000, 80000, 96000, 112000,
  128000, 160000, 192000, 224000, 256000, 320000
};

/* MPEG-2 LSF Layer III bitrates */
static
unsigned long const lsf_bitrate[15] = {
  0, 8000, 16000, 24000, 32000, 40000, 48000, 56000, 64000,
  80000, 96000, 112000, 128000, 144000, 160000
};

static
unsigned int const samplerate_table[3] = { 44100, 48000, 32000 };

static
int ensure_capacity(unsigned char **buffer, unsigned long *cap,
		    unsigned long need)
{
  unsigned char *grown;
  unsigned long new_cap;

  if (need <= *cap)
    return 0;

  new_cap = *cap ? *cap : 2048;
  while (new_cap < need) {
    if (new_cap > ((unsigned long) -1) / 2)
      return -1;
    new_cap *= 2;
  }

  grown = realloc(*buffer, new_cap);
  if (grown == 0)
    return -1;

  *buffer = grown;
  *cap = new_cap;
  return 0;
}

/* read n bits (n <= 24) MSB-first from a byte buffer */
static
unsigned int read_bits(unsigned char const *p, unsigned int bit,
		       unsigned int n)
{
  unsigned int value = 0;

  while (n--) {
    value = (value << 1) |
      ((p[bit / 8] >> (7 - (bit % 8))) & 1);
    ++bit;
  }

  return value;
}

/*
 * Parse one physical frame header and its side information.
 *
 * Returns:
 *	 0  a complete frame is available in the buffer
 *	 1  the header is recognizable but more bytes are needed
 *	-1  the header or side information is invalid or unsupported
 */
static
int parse_frame(unsigned char const *frame, unsigned long available,
		struct adu_packer_header *info)
{
  unsigned int id25, id, layer, protection, index, padding, mode_raw;
  unsigned int si_len, side_bits, bit, gr, ch, ngr;
  unsigned long bitrate;
  unsigned char const *side;

  if (available < ADU_HEADER_LEN)
    return 1;

  if (!(frame[0] == 0xff && (frame[1] & 0xe0) == 0xe0))
    return -1;

  id25       = ((frame[1] >> 4) & 1) ^ 1;	/* MPEG 2.5 indicator */
  id         = (frame[1] >> 3) & 1;		/* MPEG version */
  layer      = 4 - ((frame[1] >> 1) & 3);
  protection = (frame[1] & 1) ^ 1;

  /* MPEG 2.5 and anything but Layer III are not supported */
  if (id25 || layer != 3)
    return -1;

  index = (frame[2] >> 4) & 0x0f;
  if (index == 0 || index == 15)	/* free format / forbidden */
    return -1;

  if (((frame[2] >> 2) & 3) == 3)	/* reserved sample rate */
    return -1;

  padding  = (frame[2] >> 1) & 1;
  mode_raw = (frame[3] >> 6) & 3;

  info->lsf        = id == 0;
  info->protection = protection;
  info->nch        = (mode_raw == 3) ? 1 : 2;

  bitrate = info->lsf ? lsf_bitrate[index] : mpeg1_bitrate[index];
  info->samplerate = samplerate_table[(frame[2] >> 2) & 3];
  if (info->lsf)
    info->samplerate /= 2;

  if (info->lsf)
    info->frame_len = 72UL * bitrate / info->samplerate + padding;
  else
    info->frame_len = 144UL * bitrate / info->samplerate + padding;

  si_len = info->lsf ?
    (info->nch == 1 ? 9 : 17) : (info->nch == 1 ? 17 : 32);

  info->prefix_len = ADU_HEADER_LEN + 2UL * protection + si_len;
  if (info->prefix_len >= info->frame_len)
    return -1;

  if (available < info->frame_len)
    return 1;

  side = frame + ADU_HEADER_LEN + 2UL * protection;

  info->main_begin = read_bits(side, 0, info->lsf ? 8 : 9);

  /* Walk the side information exactly as the decoder does so the sum of
     part2_3_length is known without trusting the ancillary tail. */

  ngr = info->lsf ? 1 : 2;
  bit = (info->lsf ? 8 : 9) +
        (info->lsf ? (info->nch == 1 ? 1 : 2)
	           : (info->nch == 1 ? 5 : 3));
  if (!info->lsf)
    bit += 4 * info->nch;			/* scfsi */

  info->data_bits = 0;

  for (gr = 0; gr < ngr; ++gr) {
    for (ch = 0; ch < (unsigned int) info->nch; ++ch) {
      unsigned int window_switching;

      info->data_bits += read_bits(side, bit, 12);	/* part2_3_length */
      bit += 12 + 9 + 8 + (info->lsf ? 9 : 4);

      window_switching = read_bits(side, bit, 1);
      bit += 1;

      if (window_switching) {
	bit += 2 + 1;				/* block_type, mixed */
	bit += 2 * 5 + 3 * 3;			/* tables, subblock gain */
      }
      else {
	bit += 3 * 5 + 4 + 3;			/* tables, regions */
      }

      bit += info->lsf ? 2 : 3;			/* scalefac/count1 flags */
    }
  }

  side_bits = si_len * 8;
  if (bit != side_bits)
    return -1;

  return 0;
}

static
int emit_pending(struct mad_adu_packer *packer, unsigned long end)
{
  struct adu_pending_frame *frame = &packer->pending;
  unsigned long body_len, total;
  unsigned int main_begin;
  unsigned long offset;

  body_len = end - frame->start;
  total = ADU_DESCRIPTOR_LEN + frame->prefix_len + body_len;

  if (ensure_capacity(&packer->out, &packer->out_cap, total) == -1) {
    packer->failed = 1;
    return -1;
  }

  main_begin = frame->main_begin;

  /* ADU descriptor: MBZ(1) | main_data_begin(9) | reserved(6, zero) */
  packer->out[0] = (unsigned char) ((main_begin >> 2) & 0x7f);
  packer->out[1] = (unsigned char) ((main_begin & 0x03) << 6);

  memcpy(packer->out + ADU_DESCRIPTOR_LEN,
	 frame->prefix, frame->prefix_len);

  offset = frame->start - packer->axis_origin;
  memcpy(packer->out + ADU_DESCRIPTOR_LEN + frame->prefix_len,
	 packer->axis + offset, body_len);

  if (packer->emit(packer->user, packer->out, total) != 0) {
    packer->failed = 1;
    return -1;
  }

  return 0;
}

static
int release_axis(struct mad_adu_packer *packer, unsigned long keep_from)
{
  unsigned long drop;

  if (keep_from < packer->axis_origin)
    return -1;

  drop = keep_from - packer->axis_origin;
  if (drop) {
    memmove(packer->axis, packer->axis + drop,
	    packer->axis_len - drop);
    packer->axis_len    -= drop;
    packer->axis_origin = keep_from;
  }

  return 0;
}

struct mad_adu_packer *mad_adu_packer_new(mad_adu_emit_func emit, void *user)
{
  struct mad_adu_packer *packer;

  if (emit == 0)
    return 0;

  packer = malloc(sizeof(*packer));
  if (packer == 0)
    return 0;

  packer->emit = emit;
  packer->user = user;

  packer->failed   = 0;
  packer->finished = 0;

  packer->input     = 0;
  packer->input_len = 0;
  packer->input_cap = 0;

  packer->axis        = 0;
  packer->axis_origin = 0;
  packer->axis_len    = 0;
  packer->axis_cap    = 0;
  packer->axis_end    = 0;

  packer->out     = 0;
  packer->out_cap = 0;

  packer->have_pending = 0;

  packer->have_format = 0;
  packer->lsf         = 0;
  packer->samplerate  = 0;
  packer->nch         = 0;

  return packer;
}

int mad_adu_packer_feed(struct mad_adu_packer *packer,
			unsigned char const *data, unsigned long length)
{
  if (packer == 0 || packer->failed || packer->finished)
    return -1;

  if (length == 0)
    return 0;

  if (data == 0) {
    packer->failed = 1;
    return -1;
  }

  if (ensure_capacity(&packer->input, &packer->input_cap,
		      packer->input_len + length) == -1) {
    packer->failed = 1;
    return -1;
  }

  memcpy(packer->input + packer->input_len, data, length);
  packer->input_len += length;

  while (packer->input_len) {
    struct adu_packer_header info;
    struct adu_pending_frame *frame;
    unsigned long slot_start, slot_len, body_start, tail_len;

    {
      int rc = parse_frame(packer->input, packer->input_len, &info);
      if (rc == -1) {
	/* invalid or unsupported header/side information */
	packer->failed = 1;
	return -1;
      }
      if (rc == 1)
	/* frame not yet complete; wait for the next fragment */
	break;
    }

    if (packer->have_format) {
      if (info.lsf != packer->lsf ||
	  info.samplerate != packer->samplerate ||
	  info.nch != packer->nch) {
	packer->failed = 1;
	return -1;
      }
    }
    else {
      packer->have_format = 1;
      packer->lsf         = info.lsf;
      packer->samplerate  = info.samplerate;
      packer->nch         = info.nch;
    }

    slot_start = packer->axis_end;
    body_start = slot_start - info.main_begin;

    /* main_data_begin must stay inside the known axis and the first
       frame must start the axis; frame body starts never go backwards */
    if (info.main_begin > slot_start ||
	(packer->have_pending &&
	 body_start < packer->pending.start) ||
	(!packer->have_pending && info.main_begin != 0)) {
      packer->failed = 1;
      return -1;
    }

    if (packer->have_pending) {
      unsigned long previous_end = body_start;

      if (packer->pending.data_bits >
	  (previous_end - packer->pending.start) * 8) {
	packer->failed = 1;
	return -1;
      }

      if (emit_pending(packer, previous_end) == -1)
	return -1;

      if (release_axis(packer, previous_end) == -1) {
	packer->failed = 1;
	return -1;
      }
    }

    slot_len = info.frame_len - info.prefix_len;

    if (ensure_capacity(&packer->axis, &packer->axis_cap,
			packer->axis_len + slot_len) == -1) {
      packer->failed = 1;
      return -1;
    }

    memcpy(packer->axis + packer->axis_len,
	   packer->input + info.prefix_len, slot_len);
    packer->axis_len += slot_len;
    packer->axis_end += slot_len;

    frame = &packer->pending;
    memcpy(frame->prefix, packer->input, info.prefix_len);
    frame->prefix_len = info.prefix_len;
    frame->start      = body_start;
    frame->main_begin = info.main_begin;
    frame->data_bits  = info.data_bits;
    packer->have_pending = 1;

    tail_len = packer->input_len - info.frame_len;
    memmove(packer->input,
	    packer->input + info.frame_len, tail_len);
    packer->input_len = tail_len;
  }

  return 0;
}

int mad_adu_packer_finish(struct mad_adu_packer *packer)
{
  if (packer == 0)
    return -1;

  if (packer->failed)
    return -1;

  if (packer->finished)
    return 0;

  packer->finished = 1;

  /* no complete frame ever arrived: only the empty stream is valid */
  if (!packer->have_pending) {
    if (packer->input_len != 0) {
      packer->failed = 1;
      return -1;
    }
    return 0;
  }

  /* a partial frame past the last complete one is truncation */
  if (packer->input_len != 0) {
    packer->failed = 1;
    return -1;
  }

  if (packer->pending.data_bits >
      (packer->axis_end - packer->pending.start) * 8) {
    packer->failed = 1;
    return -1;
  }

  if (emit_pending(packer, packer->axis_end) == -1)
    return -1;

  return 0;
}

void mad_adu_packer_free(struct mad_adu_packer *packer)
{
  if (packer == 0)
    return;

  free(packer->input);
  free(packer->axis);
  free(packer->out);
  free(packer);
}
