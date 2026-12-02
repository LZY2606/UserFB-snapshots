/*
Copyright (c) 2015, Cisco Systems
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice, this
  list of conditions and the following disclaimer in the documentation and/or
  other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

/* Push-style Thor decoder instance.
 *
 * The real decode lifecycle of the original Thordec command line decoder
 * (sequence header, per-packet frame decode, reorder buffer, reference
 * sliding window) is kept, but the input side is a length-prefix parser
 * fed with arbitrary byte chunks and the output side is a display-order
 * pull interface with backpressure.  Only 8 bit progressive I420 streams
 * are supported; other parameter combinations are explicitly rejected.
 */

#include <stdlib.h>
#include <string.h>

#include "push_decoder.h"

#include "global.h"
#include "maindec.h"
#include "decode_frame.h"
#include "common_frame.h"
#include "read_bits.h"
#include "simd.h"
#include "wt_matrix.h"

struct thor_decoder
{
  decoder_info_t info;
  stream_t stream;

  /* Reconstruction/reorder buffer; the last slot is scratch used by decode_frame */
  yuv_frame_t rec[MAX_REORDER_BUFFER + 1];
  yuv_frame_t ref[MAX_REF_FRAMES];
  yuv_frame_t interp[MAX_SKIP_FRAMES];
  int rec_available[MAX_REORDER_BUFFER];
  int last_frame_output;
  int decode_frame_num;

  /* Compressed packet assembly: one MAX_BUFFER_SIZE payload buffer plus
     fixed size parser state.  Input never accumulates beyond one packet. */
  unsigned char *packet;
  uint32_t packet_size;  /* Declared payload length of the current packet */
  uint32_t packet_fill;  /* Payload bytes buffered so far */
  unsigned char header[4];
  int header_fill;       /* Length prefix bytes buffered so far (0..4) */
  int have_length;       /* Prefix complete, payload incomplete */
  int packet_ready;      /* Complete packet buffered, not yet decoded */

  int started;           /* Sequence header parsed, frames allocated */
  int finished;          /* Input successfully ended */
  int error;             /* Terminal error state */
};

static void free_frames(thor_decoder *dec)
{
  int r;
  if (!dec->started)
    return;
  for (r = 0; r < MAX_REORDER_BUFFER + 1; r++)
    close_yuv_frame_lbd(&dec->rec[r]);
  for (r = 0; r < MAX_REF_FRAMES; r++)
    close_yuv_frame_lbd(&dec->ref[r]);
  if (dec->info.interp_ref) {
    for (r = 0; r < MAX_SKIP_FRAMES; r++)
      close_yuv_frame_lbd(&dec->interp[r]);
  }
  free(dec->info.deblock_data);
#if CDEF
  free(dec->info.cdef);
#endif
}

thor_decoder *thor_decoder_create(void)
{
  thor_decoder *dec = (thor_decoder *)calloc(1, sizeof(thor_decoder));
  if (!dec)
    return NULL;
  dec->packet = (unsigned char *)malloc(MAX_BUFFER_SIZE);
  if (!dec->packet) {
    free(dec);
    return NULL;
  }
  init_use_simd();
  dec->info.stream = &dec->stream;
  dec->last_frame_output = -1;
  return dec;
}

void thor_decoder_destroy(thor_decoder *dec)
{
  if (!dec)
    return;
  free_frames(dec);
  free(dec->packet);
  free(dec);
}

/* Set up all frame buffers and work areas once the sequence header is
   known.  Mirrors the allocation part of the original decoder main loop. */
static int allocate_frames(thor_decoder *dec)
{
  decoder_info_t *info = &dec->info;
  int width = info->width;
  int height = info->height;
  int r;

  if (info->qmtx)
    alloc_wmatrices(info->iwmatrix, 1);

  for (r = 0; r < MAX_REORDER_BUFFER + 1; r++)
    create_yuv_frame_lbd(&dec->rec[r], width, height, info->subsample, 0, 0,
                         info->bitdepth, info->input_bitdepth);
  for (r = 0; r < MAX_REF_FRAMES; r++) {
    create_yuv_frame_lbd(&dec->ref[r], width, height, info->subsample,
                         PADDING_Y, PADDING_Y, info->bitdepth, info->input_bitdepth);
    info->ref[r] = &dec->ref[r];
  }
  if (info->interp_ref) {
    for (r = 0; r < MAX_SKIP_FRAMES; r++) {
      create_yuv_frame_lbd(&dec->interp[r], width, height, info->subsample,
                           PADDING_Y, PADDING_Y, info->bitdepth, info->input_bitdepth);
      info->interp_frames[r] = &dec->interp[r];
    }
  }

  info->deblock_data = (deblock_data_t *)malloc((height / MIN_PB_SIZE) * (width / MIN_PB_SIZE) * sizeof(deblock_data_t));
  if (!info->deblock_data)
    return -1;
#if CDEF
  {
    int nhfb = (height + CDEF_BLOCKSIZE - 1) >> CDEF_BLOCKSIZE_LOG2;
    int nvfb = (width + CDEF_BLOCKSIZE - 1) >> CDEF_BLOCKSIZE_LOG2;
    info->cdef_enable = 1;
    info->cdef = malloc(nhfb * nvfb * sizeof(*info->cdef));
    if (!info->cdef) {
      free(info->deblock_data);
      info->deblock_data = NULL;
      return -1;
    }
  }
#endif
  return 0;
}

/* Decode the buffered packet.  Returns 0 when the packet was decoded, 1
   when the next frame would occupy a reorder slot that has not been
   delivered yet (display backpressure; the packet is kept pending and no
   decoder state is advanced) and a negative value on error. */
static int decode_pending_packet(thor_decoder *dec)
{
  decoder_info_t *info = &dec->info;
  int slot;

  if (!dec->started) {
    /* The first packet carries the sequence header followed by the first frame */
    initbits_dec(&dec->stream, dec->packet, dec->packet_size);
    read_sequence_header(info, &dec->stream);
    if (info->bitdepth != 8 || info->input_bitdepth != 8)
      return -1; /* High bitdepth is explicitly unsupported */
    if (info->subsample != 420)
      return -1; /* Only progressive I420 is supported */
    dec->started = 1; /* From here on destroy releases the frame buffers */
    if (allocate_frames(dec))
      return -1;
  }
  else {
    initbits_dec(&dec->stream, dec->packet, dec->packet_size);
  }

  /* Parse a copy of the frame header to learn which reorder slot the frame
     would occupy, without touching the real decoder state. */
  {
    decoder_info_t probe = *info;
    stream_t probe_stream = dec->stream;
    read_frame_header(&probe, &probe_stream);
    slot = probe.frame_info.display_frame_num % MAX_REORDER_BUFFER;
  }

  if (dec->rec_available[slot])
    return 1; /* Display backpressure: slot not delivered yet */

  info->frame_info.decode_order_frame_num = dec->decode_frame_num;
  decode_frame(info, dec->rec);
  dec->rec_available[slot] = 1;
  dec->decode_frame_num++;
  dec->packet_ready = 0;
  return 0;
}

int thor_decoder_feed(thor_decoder *dec, const unsigned char *data, size_t len, size_t *used)
{
  const unsigned char *p = data;
  size_t rem = len;

  if (!dec || !used)
    return -1;
  *used = 0;
  if (dec->error)
    return -1;
  if (!data && len > 0) {
    dec->error = 1;
    return -1;
  }
  if (dec->finished)
    return len > 0 ? -1 : 0;

  for (;;) {
    if (dec->packet_ready) {
      int r = decode_pending_packet(dec);
      if (r < 0) {
        dec->error = 1;
        return -1;
      }
      if (r > 0) {
        *used = len - rem;
        return 1;
      }
      continue;
    }
    if (rem == 0) {
      *used = len;
      return 0;
    }
    if (!dec->have_length) {
      while (dec->header_fill < 4 && rem > 0) {
        dec->header[dec->header_fill++] = *p++;
        rem--;
      }
      if (dec->header_fill < 4)
        continue; /* Input exhausted mid-prefix */
      dec->packet_size = ((uint32_t)dec->header[0] << 24) | ((uint32_t)dec->header[1] << 16) |
                         ((uint32_t)dec->header[2] << 8) | (uint32_t)dec->header[3];
      dec->header_fill = 0;
      /* Reject before any payload is buffered */
      if (dec->packet_size == 0 || dec->packet_size > MAX_BUFFER_SIZE) {
        dec->error = 1;
        return -1;
      }
      dec->packet_fill = 0;
      dec->have_length = 1;
      continue;
    }
    {
      size_t want = dec->packet_size - dec->packet_fill;
      size_t n = rem < want ? rem : want;
      memcpy(dec->packet + dec->packet_fill, p, n);
      dec->packet_fill += (uint32_t)n;
      p += n;
      rem -= n;
      if (dec->packet_fill == dec->packet_size) {
        dec->have_length = 0;
        dec->packet_ready = 1;
      }
    }
  }
}

int thor_decoder_next(thor_decoder *dec, thor_frame *frame)
{
  int idx;
  yuv_frame_t *f;

  if (!dec || !frame)
    return -1;
  if (dec->error)
    return -1;
  if (!dec->started)
    return 0;

  idx = (dec->last_frame_output + 1) % MAX_REORDER_BUFFER;
  if (!dec->rec_available[idx])
    return 0;

  dec->rec_available[idx] = 0;
  dec->last_frame_output++;
  f = &dec->rec[idx];
  frame->planes[0] = f->y;
  frame->planes[1] = f->u;
  frame->planes[2] = f->v;
  frame->strides[0] = (size_t)f->stride_y;
  frame->strides[1] = (size_t)f->stride_c;
  frame->strides[2] = (size_t)f->stride_c;
  frame->width = (unsigned)f->width;
  frame->height = (unsigned)f->height;
  frame->display_number = (unsigned)f->frame_num;
  return 1;
}

int thor_decoder_finish(thor_decoder *dec)
{
  if (!dec)
    return -1;
  if (dec->error)
    return -1;
  if (dec->finished)
    return 0;

  if (dec->packet_ready) {
    int r = decode_pending_packet(dec);
    if (r < 0) {
      dec->error = 1;
      return -1;
    }
    if (r > 0)
      return 1; /* Pending packet blocked by display backpressure */
  }

  /* Truncated input: half a length prefix, an incomplete payload, or no
     complete first packet ever received. */
  if (dec->header_fill > 0 || dec->have_length || !dec->started) {
    dec->error = 1;
    return -1;
  }

  dec->finished = 1;
  return 0;
}
