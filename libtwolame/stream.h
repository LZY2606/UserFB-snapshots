/*
 *  TwoLAME: an optimized MPEG Audio Layer Two encoder
 *
 *  Streaming / pausable output core (stream.c)
 *
 *  This header is shared between the streaming engine and the frame
 *  emission iterator in encode.c.  It is intentionally self-contained
 *  (only the public twolame.h + <stddef.h>) so that external test code
 *  can include it for the small observation hooks below without pulling
 *  in the internal build configuration.
 *
 */

#ifndef TWOLAME_STREAM_H
#define TWOLAME_STREAM_H

#include <stddef.h>

#include "twolame.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Progress stages of the resumable frame bit-emission cursor.
 * The numeric values are part of the test/observation ABI. */
enum twolame_frame_stage {
    TWOLAME_FW_IDLE = -1,
    TWOLAME_FW_HEADER = 0,   /* 4 byte MPEG header */
    TWOLAME_FW_CRC = 1,      /* 16 bit CRC (when error protection on) */
    TWOLAME_FW_BITALLOC = 2, /* bit allocation fields */
    TWOLAME_FW_SCFSI = 3,    /* scale factor selection information */
    TWOLAME_FW_SCALEF = 4,   /* scale factors */
    TWOLAME_FW_SAMPLES = 5,  /* quantized subband sample codewords */
    TWOLAME_FW_ZERO = 6,     /* unused-bit zero fill */
    TWOLAME_FW_PADDING = 7,  /* optional padding byte */
    TWOLAME_FW_ANCILLARY = 8 /* reserved ancillary bits */
};

/* Allocate / release the per-options streaming state. */
int twolame_stream_attach(twolame_options *glopts);
void twolame_stream_destroy(twolame_options *glopts);

/* ---- Test / observation hooks (not part of the public API) ---- */

/* Number of times a frame preparation (filter/psy/allocation/quantize)
 * has run for this options instance.  A paused frame must not advance
 * this counter again until its bytes have all been delivered. */
unsigned int twolame_stream_prepare_count(const twolame_options *glopts);

/* Number of twolame_encode_stream() calls that returned
 * TWOLAME_STREAM_NEED_SPACE. */
unsigned int twolame_stream_backpressure_count(const twolame_options *glopts);

/* Compressed bytes currently retained inside the streaming core between
 * calls: at most the single partial output byte (<= 7 bits).  The core
 * never holds a whole compressed frame. */
size_t twolame_stream_resident_bytes(const twolame_options *glopts);

/* Current emission stage of the frame being written, or TWOLAME_FW_IDLE
 * when no frame is mid-write. */
int twolame_stream_current_stage(const twolame_options *glopts);

/* Bitmask of TWOLAME_FW_* stages at which the pausable pump actually
 * stalled because the caller's output window was full.  This is the
 * observation point used by the tests to prove pauses land inside the
 * quantization fields rather than only at frame boundaries. */
unsigned int twolame_stream_stall_mask(const twolame_options *glopts);

#ifdef __cplusplus
}
#endif

#endif /* TWOLAME_STREAM_H */

// vim:ts=4:sw=4:nowrap:
