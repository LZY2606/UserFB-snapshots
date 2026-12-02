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
 * ADU (RFC 5219 section 4.1) packetization and decoding example.
 *
 *   mad_adu pack   <input.mp3> <output.adu>
 *   mad_adu decode <input.adu> <output.pcm>
 *
 * pack reads a continuous tag-free MPEG-1/2 Layer III file and writes a
 * sequence of records, each made of a big-endian 32-bit ADU length
 * followed by the ADU bytes.  decode reads those records and writes
 * 16-bit signed little-endian PCM with the channels interleaved.
 */

# include <stdio.h>
# include <stdlib.h>
# include <string.h>

# include "mad.h"
# include "adu.h"

struct adu_writer {
  FILE *out;
  int failed;
};

static
int write_record(void *user, unsigned char const *adu, unsigned long length)
{
  struct adu_writer *writer = user;
  unsigned char header[4];

  if (length > 0xffffffffUL)
    return -1;

  header[0] = (unsigned char) (length >> 24);
  header[1] = (unsigned char) (length >> 16);
  header[2] = (unsigned char) (length >> 8);
  header[3] = (unsigned char) (length);

  if (fwrite(header, 1, 4, writer->out) != 4 ||
      fwrite(adu, 1, length, writer->out) != length) {
    writer->failed = 1;
    return -1;
  }

  return 0;
}

static
unsigned char *read_file(char const *path, unsigned long *size_out)
{
  FILE *in;
  unsigned char *buffer = 0;
  unsigned long size = 0, cap = 0;

  in = fopen(path, "rb");
  if (in == 0)
    return 0;

  for (;;) {
    unsigned long count;
    unsigned char *grown;

    if (size == cap) {
      cap = cap ? cap * 2 : 16384;
      grown = realloc(buffer, cap);
      if (grown == 0) {
	free(buffer);
	fclose(in);
	return 0;
      }
      buffer = grown;
    }

    count = fread(buffer + size, 1, cap - size, in);
    size += count;

    if (count == 0)
      break;
  }

  if (ferror(in)) {
    free(buffer);
    fclose(in);
    return 0;
  }

  fclose(in);
  *size_out = size;
  return buffer;
}

static
int pack(char const *input_path, char const *output_path)
{
  unsigned char *input;
  unsigned long length, offset;
  FILE *out;
  struct adu_writer writer;
  struct mad_adu_packer *packer;
  int result = 1;

  input = read_file(input_path, &length);
  if (input == 0) {
    fprintf(stderr, "mad_adu: cannot read %s\n", input_path);
    return 1;
  }

  out = fopen(output_path, "wb");
  if (out == 0) {
    fprintf(stderr, "mad_adu: cannot write %s\n", output_path);
    free(input);
    return 1;
  }

  writer.out = out;
  writer.failed = 0;

  packer = mad_adu_packer_new(write_record, &writer);
  if (packer == 0) {
    fprintf(stderr, "mad_adu: out of memory\n");
    goto done;
  }

  /* feed deliberately small, uneven fragments */
  for (offset = 0; offset < length;) {
    unsigned long chunk = length - offset;
    if (chunk > 37)
      chunk = 37;

    if (mad_adu_packer_feed(packer, input + offset, chunk) == -1) {
      fprintf(stderr, "mad_adu: packetization failed at byte %lu\n",
	      offset);
      goto done;
    }

    offset += chunk;
  }

  if (mad_adu_packer_finish(packer) == -1 || writer.failed) {
    fprintf(stderr, "mad_adu: packetization failed at end of input\n");
    goto done;
  }

  result = 0;

 done:
  mad_adu_packer_free(packer);
  free(input);
  if (fclose(out) != 0)
    result = 1;
  return result;
}

/*
 * Convert a MAD Q28 fixed-point sample to a 16-bit signed value using
 * the same rounding and clipping as minimad: add 2^12 for rounding,
 * saturate to [-1, 1), then right-shift by 13.
 */
static
signed int scale(mad_fixed_t sample)
{
  sample += (1L << (MAD_F_FRACBITS - 16));

  if (sample >= MAD_F_ONE)
    sample = MAD_F_ONE - 1;
  else if (sample < -MAD_F_ONE)
    sample = -MAD_F_ONE;

  return sample >> (MAD_F_FRACBITS + 1 - 16);
}

static
int put_pcm16le(FILE *out, signed int sample)
{
  unsigned char bytes[2];

  bytes[0] = (unsigned char) (sample & 0xff);
  bytes[1] = (unsigned char) ((sample >> 8) & 0xff);

  return fwrite(bytes, 1, 2, out) == 2;
}

static
int decode(char const *input_path, char const *output_path)
{
  unsigned char *input;
  unsigned long length, offset;
  FILE *out;
  struct mad_stream stream;
  struct mad_frame frame;
  struct mad_synth synth;
  int result = 1;

  input = read_file(input_path, &length);
  if (input == 0) {
    fprintf(stderr, "mad_adu: cannot read %s\n", input_path);
    return 1;
  }

  out = fopen(output_path, "wb");
  if (out == 0) {
    fprintf(stderr, "mad_adu: cannot write %s\n", output_path);
    free(input);
    return 1;
  }

  mad_stream_init(&stream);
  mad_frame_init(&frame);
  mad_synth_init(&synth);

  offset = 0;

  while (offset < length) {
    unsigned long adu_length;
    unsigned int nchannels, nsamples, channel;

    if (length - offset < 4) {
      fprintf(stderr, "mad_adu: truncated record header\n");
      goto done;
    }

    adu_length = ((unsigned long) input[offset] << 24) |
		 ((unsigned long) input[offset + 1] << 16) |
		 ((unsigned long) input[offset + 2] << 8) |
		 ((unsigned long) input[offset + 3]);
    offset += 4;

    if (adu_length > length - offset) {
      fprintf(stderr, "mad_adu: truncated ADU record\n");
      goto done;
    }

    if (mad_frame_decode_adu(&frame, &stream,
			     input + offset, adu_length) == -1) {
      fprintf(stderr, "mad_adu: decoding failed: %s\n",
	      mad_stream_errorstr(&stream));
      goto done;
    }

    offset += adu_length;

    mad_synth_frame(&synth, &frame);

    nchannels = synth.pcm.channels;
    nsamples  = synth.pcm.length;

    for (unsigned int sample = 0; sample < nsamples; ++sample) {
      for (channel = 0; channel < nchannels; ++channel) {
	if (!put_pcm16le(out, scale(synth.pcm.samples[channel][sample]))) {
	  fprintf(stderr, "mad_adu: output write failed\n");
	  goto done;
	}
      }
    }
  }

  result = 0;

 done:
  mad_frame_finish(&frame);
  mad_stream_finish(&stream);
  free(input);
  if (fclose(out) != 0)
    result = 1;
  return result;
}

int main(int argc, char *argv[])
{
  if (argc == 4 && strcmp(argv[1], "pack") == 0)
    return pack(argv[2], argv[3]);

  if (argc == 4 && strcmp(argv[1], "decode") == 0)
    return decode(argv[2], argv[3]);

  fprintf(stderr,
	  "usage: %s pack <input.mp3> <output.adu>\n"
	  "       %s decode <input.adu> <output.pcm>\n",
	  argv[0], argv[0]);
  return 2;
}
