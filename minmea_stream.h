/*
 * Incremental NMEA 0183 sentence framing on top of minmea.
 *
 * Serial ports, sockets and log replays deliver bytes in arbitrary pieces.
 * minmea_stream turns such a byte stream into whole sentences and reports
 * everything it had to throw away, with the exact byte range in the stream.
 *
 * This program is free software. It comes without any warranty, to the extent
 * permitted by applicable law. You can redistribute it and/or modify it under
 * the terms of the Do What The Fuck You Want To Public License, Version 2, as
 * published by Sam Hocevar. See the COPYING file for more details.
 */

#ifndef MINMEA_STREAM_H
#define MINMEA_STREAM_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "minmea.h"

#ifndef MINMEA_STREAM_BUFFER_SIZE
#define MINMEA_STREAM_BUFFER_SIZE 128
#endif

/* A full-length sentence needs room for the opening '$', the
 * MINMEA_MAX_SENTENCE_LENGTH body bytes and the optional "\r\n" terminator.
 * The line buffer is never made smaller than that, so an aggressively small
 * MINMEA_STREAM_BUFFER_SIZE cannot cause a valid sentence to be truncated. */
#define MINMEA_STREAM_LINE_CAP (MINMEA_STREAM_BUFFER_SIZE > (MINMEA_MAX_SENTENCE_LENGTH + 3) \
                                ? MINMEA_STREAM_BUFFER_SIZE \
                                : (MINMEA_MAX_SENTENCE_LENGTH + 3))

/*
 * Framing rules (identical no matter how the input is split into feeds):
 *
 *  - A sentence starts at '$' and ends at the next '\n' (inclusive).  Bytes
 *    outside of a sentence are ignored.
 *  - The body of a sentence is everything from '$' up to, but excluding, the
 *    terminating "\n" or "\r\n".  A body longer than MINMEA_MAX_SENTENCE_LENGTH
 *    bytes is reported as MINMEA_STREAM_OVERLONG.
 *  - A '$' seen before the terminator ends the current sentence early: the
 *    bytes before it are reported as MINMEA_STREAM_TRUNCATED (or OVERLONG if
 *    the body is already too long) and a new sentence starts at that '$'.
 *    End of input does the same for a sentence still open at
 *    minmea_stream_finish().
 *  - A complete sentence of acceptable length is checked with minmea_check().
 *    Bytes outside 0x20..0x7e in the body (other than the final '\r') make it
 *    MINMEA_STREAM_MALFORMED; a well-formed "*hh" field that does not match
 *    the XOR of the body makes it MINMEA_STREAM_BAD_CHECKSUM; any other
 *    rejection by minmea_check() is MINMEA_STREAM_MALFORMED.  Otherwise the
 *    sentence is delivered as MINMEA_STREAM_SENTENCE.
 *
 * Every event carries [start, end): absolute byte offsets in the stream, end
 * exclusive.  An event is delivered from the minmea_stream_feed() (or
 * minmea_stream_finish()) call that supplied the byte which decided it.
 */

enum minmea_stream_event_kind {
    MINMEA_STREAM_SENTENCE = 0,
    MINMEA_STREAM_BAD_CHECKSUM,
    MINMEA_STREAM_MALFORMED,
    MINMEA_STREAM_TRUNCATED,
    MINMEA_STREAM_OVERLONG,
};

struct minmea_stream_event {
    enum minmea_stream_event_kind kind;
    uint64_t start;
    uint64_t end;
    /* NUL-terminated sentence including its line terminator; only set for
     * MINMEA_STREAM_SENTENCE and valid during the callback. */
    const char *sentence;
};

typedef void (*minmea_stream_callback)(void *ctx, const struct minmea_stream_event *event);

struct minmea_stream {
    bool strict;
    minmea_stream_callback callback;
    void *ctx;
    uint64_t offset;      /* stream offset of the next byte to be fed */
    uint64_t line_start;  /* stream offset of the opening '$' of the open line */
    size_t line_len;      /* bytes of the open line kept in line[] */
    bool in_line;         /* a sentence is open: '$' seen, no terminator yet */
    bool overlong;        /* body of the open line already exceeded the limit */
    char line[MINMEA_STREAM_LINE_CAP];
};

void minmea_stream_init(struct minmea_stream *stream, bool strict,
                        minmea_stream_callback callback, void *ctx);
void minmea_stream_feed(struct minmea_stream *stream, const void *data, size_t len);
void minmea_stream_finish(struct minmea_stream *stream);

const char *minmea_stream_kind_name(enum minmea_stream_event_kind kind);

#ifdef __cplusplus
}
#endif

#endif /* MINMEA_STREAM_H */
