/*
Copyright (c) 2015-2016, Apple Inc. All rights reserved.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:

1.  Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.

2.  Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer
    in the documentation and/or other materials provided with the distribution.

3.  Neither the name of the copyright holder(s) nor the names of any contributors may be used to endorse or promote products derived
    from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

// LZFSE decode API

#include "lzfse.h"
#include "lzfse_internal.h"

size_t lzfse_decode_scratch_size() { return sizeof(lzfse_decoder_state); }

/*! @abstract Continue decoding the stream in \p s until the end-of-stream
 *  marker or an error, discarding the output.
 *
 *  This is used when the caller's destination buffer filled up: a full
 *  buffer may simply mean that a valid stream needs more space, but it can
 *  also happen with a corrupt stream that produced a buffer full of output
 *  before the corruption was detected.  The only way to tell the two apart
 *  is to decode the remainder of the stream.
 *
 *  The output is decoded into a temporary sliding window; the window keeps
 *  the maximum match distance worth of already-emitted bytes so that match
 *  copies and match distance checks see the same history they would see
 *  with a single large buffer.  On return, the destination pointers in
 *  \p s reference freed memory and must not be used by the caller.
 *
 *  @return The final decoder status: LZFSE_STATUS_OK if the stream decoded
 *  cleanly to its end-of-stream marker, LZFSE_STATUS_SRC_EMPTY if the
 *  source is truncated, LZFSE_STATUS_ERROR if the stream is invalid. */
static int lzfse_decode_validate_remainder(lzfse_decoder_state *s) {
  //  Matches may reference up to LZFSE_ENCODE_MAX_D_VALUE bytes of
  //  already-emitted output, so keep that much history in front of the
  //  current write position.
  const size_t history_size = LZFSE_ENCODE_MAX_D_VALUE;
  const size_t window_size = 1 << 20;
  uint8_t *buf = (uint8_t *)malloc(history_size + window_size);
  if (buf == NULL)
    return LZFSE_STATUS_ERROR; // cannot validate, report failure

  //  Seed the window with the tail of the output produced so far.
  size_t written = (size_t)(s->dst - s->dst_begin);
  size_t history = written < history_size ? written : history_size;
  memcpy(buf, s->dst - history, history);
  s->dst_begin = buf;
  s->dst = buf + history;
  s->dst_end = buf + history_size + window_size;

  int status = LZFSE_STATUS_DST_FULL;
  while (status == LZFSE_STATUS_DST_FULL) {
    status = lzfse_decode(s);
    if (status != LZFSE_STATUS_DST_FULL)
      break;
    //  The window is full; slide it, keeping only the trailing history.
    size_t available = (size_t)(s->dst - s->dst_begin);
    size_t keep = available < history_size ? available : history_size;
    memmove(buf, s->dst - keep, keep);
    s->dst_begin = buf;
    s->dst = buf + keep;
    s->dst_end = buf + history_size + window_size;
  }

  free(buf);
  return status;
}

/*! @abstract Decode \p src_buffer into \p dst_buffer using
 *  \p scratch_buffer as workspace, and report the detailed outcome.
 *  @return LZFSE_STATUS_OK if the stream was fully decoded (\p *dst_used
 *  bytes written, possibly zero), LZFSE_STATUS_DST_FULL if the stream is
 *  valid but does not fit in the destination buffer (the buffer was
 *  filled with a valid prefix of the output), or LZFSE_STATUS_ERROR if
 *  the input stream is corrupt or truncated. */
static int lzfse_decode_buffer_with_scratch_status(
    uint8_t *__restrict dst_buffer, size_t dst_size,
    const uint8_t *__restrict src_buffer, size_t src_size,
    void *__restrict scratch_buffer, size_t *__restrict dst_used) {
  lzfse_decoder_state *s = (lzfse_decoder_state *)scratch_buffer;
  memset(s, 0x00, sizeof(*s));

  // Initialize state
  s->src = src_buffer;
  s->src_begin = src_buffer;
  s->src_end = s->src + src_size;
  s->dst = dst_buffer;
  s->dst_begin = dst_buffer;
  s->dst_end = dst_buffer + dst_size;

  // Decode
  int status = lzfse_decode(s);
  if (status == LZFSE_STATUS_DST_FULL) {
    //  The destination buffer is full.  Validate the remainder of the
    //  stream to distinguish a valid stream that merely needs a larger
    //  buffer from a corrupt one.
    if (lzfse_decode_validate_remainder(s) != LZFSE_STATUS_OK)
      return LZFSE_STATUS_ERROR;
    *dst_used = dst_size;
    return LZFSE_STATUS_DST_FULL;
  }
  if (status != LZFSE_STATUS_OK)
    return LZFSE_STATUS_ERROR; // corrupt or truncated input
  *dst_used = (size_t)(s->dst - dst_buffer); // bytes written
  return LZFSE_STATUS_OK;
}

size_t lzfse_decode_buffer_with_scratch(uint8_t *__restrict dst_buffer,
                         size_t dst_size, const uint8_t *__restrict src_buffer,
                         size_t src_size, void *__restrict scratch_buffer) {
  size_t dst_used = 0;
  int status = lzfse_decode_buffer_with_scratch_status(
      dst_buffer, dst_size, src_buffer, src_size, scratch_buffer, &dst_used);
  if (status == LZFSE_STATUS_DST_FULL)
    return dst_size;
  if (status != LZFSE_STATUS_OK)
    return 0;      // failed
  return dst_used; // bytes written
}

int lzfse_decode_buffer_with_status(uint8_t *__restrict dst_buffer,
                                    size_t dst_size,
                                    const uint8_t *__restrict src_buffer,
                                    size_t src_size,
                                    void *__restrict scratch_buffer,
                                    size_t *__restrict dst_used) {
  int has_malloc = 0;
  int status = LZFSE_DECODE_STATUS_ERROR;
  size_t used = 0;

  // Deal with the possible NULL pointer
  if (scratch_buffer == NULL) {
    // +1 in case scratch size could be zero
    scratch_buffer = malloc(lzfse_decode_scratch_size() + 1);
    has_malloc = 1;
  }
  if (scratch_buffer != NULL) {
    int internal_status = lzfse_decode_buffer_with_scratch_status(
        dst_buffer, dst_size, src_buffer, src_size, scratch_buffer, &used);
    if (internal_status == LZFSE_STATUS_OK)
      status = LZFSE_DECODE_STATUS_OK;
    else if (internal_status == LZFSE_STATUS_DST_FULL)
      status = LZFSE_DECODE_STATUS_DST_FULL;
  }
  if (has_malloc)
    free(scratch_buffer);
  if (dst_used != NULL)
    *dst_used = used;
  return status;
}

size_t lzfse_decode_buffer(uint8_t *__restrict dst_buffer, size_t dst_size,
                           const uint8_t *__restrict src_buffer,
                           size_t src_size, void *__restrict scratch_buffer) {
  int has_malloc = 0;
  size_t ret = 0;

  // Deal with the possible NULL pointer
  if (scratch_buffer == NULL) {
    // +1 in case scratch size could be zero
    scratch_buffer = malloc(lzfse_decode_scratch_size() + 1);
    has_malloc = 1;
  }
  if (scratch_buffer == NULL)
    return 0;
  ret = lzfse_decode_buffer_with_scratch(dst_buffer,
                               dst_size, src_buffer,
                               src_size, scratch_buffer);
  if (has_malloc)
    free(scratch_buffer);
  return ret;
}
