/*
 *  TwoLAME: an optimized MPEG Audio Layer Two encoder
 *
 *  Streaming / pausable output engine
 *
 *  This file implements the public twolame_set_streaming() and
 *  twolame_encode_stream() entry points.  It keeps:
 *
 *    - the caller supplied PCM accumulation in glopts->buffer (the same
 *      arrays and copy/mix rules as the legacy interleaved entry),
 *    - one prepared frame at a time (twolame_frame_prepare() from
 *      twolame.c drives the real filter/psycho/VBR/padding/quantize
 *      production logic exactly once per frame),
 *    - a resumable bit-field cursor (twolame_frame_writer_next() in
 *      encode.c) that walks the identical field order, widths, tables
 *      and grouping rules as the legacy write path,
 *    - a tiny pausable byte pump that writes complete bytes straight
 *      into the caller's destination and retains at most one partial
 *      byte (<= 7 bits) plus the current field-item position.
 *
 *  A complete compressed frame is never stored, fields are never
 *  expanded into a queue, and the legacy encode/flush entries are not
 *  used or split.
 *
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#include "twolame.h"
#include "common.h"
#include "bitbuffer.h"
#include "encode.h"
#include "stream.h"
#include "mem.h"


/* Persistent streaming state attached to twolame_options. */
struct twolame_stream {
    /* Lifecycle latches */
    int finish_locked;       /* a finish=1 batch had all its samples consumed */
    int done;               /* terminal: end reached, every byte delivered */
    int frame_active;       /* a prepared frame cursor is mid-emission */
    int tail_frame;         /* active frame is the zero-padded short tail */

    /* Resumable bit pump (persists across calls) */
    unsigned char hold;     /* partially assembled output byte */
    int hbits;              /* valid bits in hold, 0..7 */
    unsigned int item_val;  /* value of the field item currently pumped */
    int item_n;             /* bits still to pump of the current item */

    /* Output window for the current call */
    unsigned char *dst;
    size_t cap;
    size_t pos;

    /* Resumable frame field cursor */
    twolame_frame_writer fw;

    /* Observation counters (used by tests) */
    unsigned int prepare_count;
    unsigned int backpressure_count;
    unsigned int stage_stall_mask;  /* bit TWOLAME_FW_* where pump stalled */
    unsigned long long bytes_total;
};


int twolame_stream_attach(twolame_options * glopts)
{
    struct twolame_stream *sw;

    if (glopts == NULL)
        return -1;
    if (glopts->stream != NULL)
        return 0;

    sw = (struct twolame_stream *) TWOLAME_MALLOC(sizeof(struct twolame_stream));
    if (sw == NULL)
        return -1;
    memset(sw, 0, sizeof(*sw));
    glopts->stream = sw;
    return 0;
}


void twolame_stream_destroy(twolame_options * glopts)
{
    if (glopts == NULL)
        return;
    if (glopts->stream != NULL) {
        TWOLAME_FREE(glopts->stream);
        glopts->stream = NULL;
    }
}


unsigned int twolame_stream_prepare_count(const twolame_options * glopts)
{
    if (glopts == NULL || glopts->stream == NULL)
        return 0;
    return glopts->stream->prepare_count;
}


unsigned int twolame_stream_backpressure_count(const twolame_options * glopts)
{
    if (glopts == NULL || glopts->stream == NULL)
        return 0;
    return glopts->stream->backpressure_count;
}


size_t twolame_stream_resident_bytes(const twolame_options * glopts)
{
    const struct twolame_stream *sw;
    if (glopts == NULL || glopts->stream == NULL)
        return 0;
    sw = glopts->stream;
    /* The only compressed output held between calls is the single
     * partial byte accumulator (its valid payload is <= 7 bits). */
    return sw->hbits > 0 ? 1 : 0;
}


int twolame_stream_current_stage(const twolame_options * glopts)
{
    const struct twolame_stream *sw;
    if (glopts == NULL || glopts->stream == NULL)
        return TWOLAME_FW_IDLE;
    sw = glopts->stream;
    if (!sw->frame_active)
        return TWOLAME_FW_IDLE;
    return sw->fw.stage;
}


unsigned int twolame_stream_stall_mask(const twolame_options * glopts)
{
    if (glopts == NULL || glopts->stream == NULL)
        return 0;
    return glopts->stream->stage_stall_mask;
}


int twolame_set_streaming(twolame_options * glopts, int streaming)
{
    if (glopts == NULL)
        return -1;
    if (streaming != 0 && streaming != 1)
        return -1;
    /* Only accepted before twolame_init_params() has run. */
    if (glopts->twolame_init)
        return -1;
    glopts->streaming_enabled = streaming ? 1 : 0;
    return 0;
}


/* Copy up to `frames` interleaved int16 samples from pcm into the
 * per-frame accumulation buffer, using exactly the same channel stride
 * and placement rules as twolame_encode_buffer_interleaved().
 * Returns the number of samples per channel copied. */
static size_t stream_copy_pcm(twolame_options * glopts, const short int *pcm, size_t frames)
{
    size_t copied = 0;
    int channels_in = glopts->num_channels_in;

    while (copied < frames && glopts->samples_in_buffer < TWOLAME_SAMPLES_PER_FRAME) {
        int room = TWOLAME_SAMPLES_PER_FRAME - (int) glopts->samples_in_buffer;
        size_t want = frames - copied;
        int n = (size_t) room < want ? room : (int) want;
        unsigned int pos = glopts->samples_in_buffer;
        int i;

        if (channels_in == 2) {
            for (i = 0; i < n; i++) {
                glopts->buffer[0][pos + i] = *pcm++;
                glopts->buffer[1][pos + i] = *pcm++;
            }
        } else {
            for (i = 0; i < n; i++)
                glopts->buffer[0][pos + i] = *pcm++;
        }

        glopts->samples_in_buffer += (unsigned int) n;
        copied += (size_t) n;
    }
    return copied;
}


/* Pump the current field item through the MSB-first byte packer into
 * the call's destination window.  Packing matches buffer_putbits() in
 * bitbuffer_inline.h bit for bit.
 *
 * Returns 0 when the item has been fully consumed, 1 when the output
 * window is full and the call must backpressure.  On stall the partial
 * byte holds at most 7 bits and the unconsumed remainder of the item
 * stays in item_val/item_n for the next call. */
static int stream_pump_item(struct twolame_stream *sw)
{
    while (sw->item_n > 0) {
        int k = sw->item_n;
        int room_in_byte = 8 - sw->hbits;
        unsigned int bits;
        unsigned int mask;

        if (k > room_in_byte)
            k = room_in_byte;

        /* If this chunk would complete a byte but there is no room for
         * it in the destination, stop before consuming the chunk so the
         * retained partial byte never exceeds 7 bits. */
        if (sw->hbits + k == 8 && sw->pos >= sw->cap) {
            if (sw->fw.stage >= 0 && sw->fw.stage <= 8)
                sw->stage_stall_mask |= (1u << sw->fw.stage);
            return 1;
        }

        mask = (k == 8) ? 0xffu : ((1u << k) - 1u);
        bits = (sw->item_val >> (sw->item_n - k)) & mask;
        sw->hold = (unsigned char) ((sw->hold << k) | bits);
        sw->hbits += k;
        sw->item_n -= k;

        if (sw->hbits == 8) {
            sw->dst[sw->pos++] = sw->hold;
            sw->hold = 0;
            sw->hbits = 0;
        }
    }
    return 0;
}


/* Drive the field cursor and bit pump until the current frame is fully
 * emitted or the output window fills.
 * Returns 0 = frame complete, 1 = backpressure, -1 = error. */
static int stream_pump_frame(twolame_options * glopts, struct twolame_stream *sw)
{
    unsigned int val;
    int nbits;

    for (;;) {
        if (sw->item_n > 0) {
            if (stream_pump_item(sw) != 0)
                return 1;
        }

        if (twolame_frame_writer_next(glopts, &sw->fw, &val, &nbits) == 1) {
            /* The cursor reached the end of the frame sequence. */
            sw->frame_active = 0;
            return 0;
        }
        if (nbits <= 0)
            return -1;

        sw->item_val = val;
        sw->item_n = nbits;
    }
}


/* Run the one-time frame preparation and arm the emission cursor. */
static int stream_start_frame(twolame_options * glopts, struct twolame_stream *sw, int tail)
{
    unsigned int crc_value = 0;

    if (twolame_frame_prepare(glopts) != 0)
        return -1;

    sw->prepare_count++;

    /* The CRC must be correct in the bytes that are delivered first;
     * compute it from the prepared arrays before emitting the CRC
     * field (the scratch run uses the production writers). */
    if (glopts->error_protection)
        crc_value = twolame_frame_crc_value(glopts);

    twolame_frame_writer_init(glopts, &sw->fw, crc_value);
    sw->frame_active = 1;
    sw->tail_frame = tail;
    sw->item_val = 0;
    sw->item_n = 0;
    return 0;
}


int twolame_encode_stream(twolame_options * glopts,
                          const short int pcm[],
                          size_t frames,
                          size_t *used,
                          unsigned char *dst,
                          size_t capacity,
                          size_t *written,
                          int finish)
{
    struct twolame_stream *sw;
    const short int *p;
    size_t frames_left;
    size_t used_total = 0;

    /* Counter pointers are mandatory.  For every illegal call the
     * writable counters are cleared and no state is advanced. */
    if (glopts == NULL || used == NULL || written == NULL)
        return TWOLAME_STREAM_ERROR;
    *used = 0;
    *written = 0;

    if (!glopts->streaming_enabled || !glopts->twolame_init || glopts->stream == NULL)
        return TWOLAME_STREAM_ERROR;
    if (finish != 0 && finish != 1)
        return TWOLAME_STREAM_ERROR;
    if (frames > 0 && pcm == NULL)
        return TWOLAME_STREAM_ERROR;
    if (capacity > 0 && dst == NULL)
        return TWOLAME_STREAM_ERROR;

    sw = glopts->stream;

    /* Once the end has been locked only zero-input draining is allowed. */
    if (sw->finish_locked && frames > 0)
        return TWOLAME_STREAM_ERROR;

    /* No output space: pure backpressure.  Explicitly does not consume
     * input and does not latch finish. */
    if (capacity == 0) {
        sw->backpressure_count++;
        return TWOLAME_STREAM_NEED_SPACE;
    }

    /* Terminal state: the finished stream has already been delivered.
     * Repeated draining returns DONE with zero counts. */
    if (sw->done)
        return TWOLAME_STREAM_DONE;

    /* Attach this call's output window.  The persistent pump/cursor
     * state is independent of the previous call's buffer. */
    sw->dst = dst;
    sw->cap = capacity;
    sw->pos = 0;

    p = pcm;
    frames_left = frames;

    for (;;) {
        /* 1) Finish a frame whose write stage is already paused. */
        if (sw->frame_active) {
            int rc = stream_pump_frame(glopts, sw);
            if (rc == 1) {
                sw->backpressure_count++;
                sw->bytes_total += sw->pos;
                *used = used_total;
                *written = sw->pos;
                return TWOLAME_STREAM_NEED_SPACE;
            }
            if (rc < 0)
                return TWOLAME_STREAM_ERROR;

            /* The frame's bytes are all delivered: release its samples. */
            if (sw->tail_frame) {
                glopts->samples_in_buffer = 0;
                sw->tail_frame = 0;
            } else {
                glopts->samples_in_buffer -= TWOLAME_SAMPLES_PER_FRAME;
            }
        }

        /* 2) Consume as much of this call's PCM as the frame buffer holds. */
        if (frames_left > 0) {
            size_t got = stream_copy_pcm(glopts, p, frames_left);
            p += got * (size_t) glopts->num_channels_in;
            used_total += got;
            frames_left -= got;
        }

        /* A finish=1 batch is locked as soon as THIS call's frames have
         * all been consumed, even if the write stage of the resulting
         * frame still needs output space.  After the latch only
         * zero-input drains are accepted. */
        if (finish == 1 && frames_left == 0)
            sw->finish_locked = 1;

        /* 3) A full 1152-sample frame is ready: prepare it exactly once
         *    and immediately start its pausable write stage. */
        if (glopts->samples_in_buffer >= TWOLAME_SAMPLES_PER_FRAME) {
            if (stream_start_frame(glopts, sw, 0) != 0)
                return TWOLAME_STREAM_ERROR;
            continue;
        }

        /* 4) This call's batch is fully consumed.  A finish=1 batch
         *    locks the end at this point (and only here). */
        if (finish == 1 && frames_left == 0) {
            sw->finish_locked = 1;

            if (glopts->samples_in_buffer > 0) {
                /* Short tail: the legacy flush rule zero-pads the
                 * residual to a full frame and encodes it once. */
                unsigned int k = glopts->samples_in_buffer;
                unsigned int i;
                for (i = k; i < TWOLAME_SAMPLES_PER_FRAME; i++) {
                    glopts->buffer[0][i] = 0;
                    glopts->buffer[1][i] = 0;
                }
                if (stream_start_frame(glopts, sw, 1) != 0)
                    return TWOLAME_STREAM_ERROR;
                continue;
            }

            /* No residual samples (empty stream or exact frame multiple):
             * no tail frame is produced. */
            sw->done = 1;
            sw->bytes_total += sw->pos;
            *used = used_total;
            *written = sw->pos;
            return TWOLAME_STREAM_DONE;
        }

        /* 5) Nothing pending that this call can advance. */
        if (sw->finish_locked) {
            /* A locked finish with no active tail means the stream is
             * complete (e.g. a zero-input drain after the last frame). */
            sw->done = 1;
            sw->bytes_total += sw->pos;
            *used = used_total;
            *written = sw->pos;
            return TWOLAME_STREAM_DONE;
        }

        sw->bytes_total += sw->pos;
        *used = used_total;
        *written = sw->pos;
        return TWOLAME_STREAM_ACCEPTED;
    }
}

// vim:ts=4:sw=4:nowrap:
