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

/* Push-style Thor decoder instance interface.
 *
 * Feeds arbitrary sized chunks of the raw (length-prefixed) Thor stream to
 * an opaque decoder instance and delivers reconstructed frames in display
 * order.  Supports 8 bit progressive I420 streams; anything else is
 * explicitly rejected.
 */

#if !defined(_THOR_PUSH_DECODER_H_)
#define _THOR_PUSH_DECODER_H_

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct thor_decoder thor_decoder;

typedef struct
{
  const unsigned char *planes[3]; /* Y, U, V */
  size_t strides[3];              /* Byte distance between rows */
  unsigned width;
  unsigned height;
  unsigned display_number;
} thor_frame;

thor_decoder *thor_decoder_create(void);
void thor_decoder_destroy(thor_decoder *dec);

/* Feed raw stream bytes.  *used is always set to zero first and then to the
 * number of bytes consumed from data.  Returns 0 when all input was
 * consumed, 1 on display backpressure (fetch frames with thor_decoder_next,
 * then resume with the unconsumed suffix; thor_decoder_feed(dec, NULL, 0,
 * used) retries the pending packet), and a negative value on error.
 * data may only be NULL when the length is 0. */
int thor_decoder_feed(thor_decoder *dec, const unsigned char *data, size_t len, size_t *used);

/* Delivers the next frame in display order.  Returns 1 when *frame was
 * filled, 0 when no frame is currently available and a negative value on
 * error.  The pixel memory is borrowed and only valid until the next call
 * to any interface of this instance. */
int thor_decoder_next(thor_decoder *dec, thor_frame *frame);

/* Declares the input complete at a clean packet boundary.  Returns 0 on
 * success (repeated calls return 0), 1 when a pending packet is blocked by
 * display backpressure (fetch frames and finish again) and a negative value
 * on truncation or other errors.  After a successful finish, feeding
 * non-empty input returns a negative value.  In the error state all of
 * feed/next/finish return negative values; destroy is always allowed. */
int thor_decoder_finish(thor_decoder *dec);

#ifdef __cplusplus
}
#endif

#endif
