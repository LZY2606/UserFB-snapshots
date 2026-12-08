/*
 * This program is free software. It comes without any warranty, to the extent
 * permitted by applicable law. You can redistribute it and/or modify it under
 * the terms of the Do What The Fuck You Want To Public License, Version 2, as
 * published by Sam Hocevar. See the COPYING file for more details.
 */

#include "minmea_stream.h"

#include <string.h>

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static void emit(struct minmea_stream *stream, enum minmea_stream_event_kind kind,
                 uint64_t start, uint64_t end, const char *sentence)
{
    struct minmea_stream_event event;
    event.kind = kind;
    event.start = start;
    event.end = end;
    event.sentence = sentence;
    stream->callback(stream->ctx, &event);
}

/* line[0] == '$', line[len - 1] == '\n'. */
static void finish_sentence(struct minmea_stream *stream, const char *line, size_t len,
                            uint64_t start)
{
    uint64_t end = start + len;
    size_t body = len - 1;
    if (body > 0 && line[body - 1] == '\r')
        body--;

    if (body > MINMEA_MAX_SENTENCE_LENGTH) {
        emit(stream, MINMEA_STREAM_OVERLONG, start, end, NULL);
        return;
    }

    for (size_t i = 0; i < body; i++) {
        unsigned char c = (unsigned char) line[i];
        if (c < 0x20 || c > 0x7e) {
            emit(stream, MINMEA_STREAM_MALFORMED, start, end, NULL);
            return;
        }
    }

    char copy[MINMEA_MAX_SENTENCE_LENGTH + 3];
    memcpy(copy, line, len);
    copy[len] = '\0';

    if (minmea_check(copy, stream->strict)) {
        emit(stream, MINMEA_STREAM_SENTENCE, start, end, copy);
        return;
    }

    const char *star = memchr(copy, '*', body);
    if (star != NULL && (size_t) (star - copy) + 2 < body) {
        int hi = hexval(star[1]);
        int lo = hexval(star[2]);
        if (hi >= 0 && lo >= 0 && minmea_checksum(copy) != (uint8_t) (hi << 4 | lo)) {
            emit(stream, MINMEA_STREAM_BAD_CHECKSUM, start, end, NULL);
            return;
        }
    }
    emit(stream, MINMEA_STREAM_MALFORMED, start, end, NULL);
}

/* Keep the first sizeof(line) bytes of the open line.  A line of acceptable
 * length always fits in full; an over-long one only needs its stream offsets,
 * so the surplus is counted instead of copied. */
static void store_byte(struct minmea_stream *stream, char c)
{
    if (stream->line_len < sizeof(stream->line))
        stream->line[stream->line_len++] = c;
}

/* A sentence ended by '\n' at stream offset end - 1. */
static void close_line(struct minmea_stream *stream, uint64_t end)
{
    if (stream->overlong) {
        /* The final '\r' belongs to the "\r\n" terminator, not the body, so
         * stripping it can bring a body of MAX+1 raw bytes back down to the
         * limit; this mirrors finish_sentence().  Such a line still fits in
         * line[] in full, so fall through to the normal checks. */
        size_t raw_body = (size_t) (end - stream->line_start) - 1;
        bool final_cr = stream->line_len > 1 &&
                        stream->line[stream->line_len - 1] == '\r';
        if (!(final_cr && raw_body == MINMEA_MAX_SENTENCE_LENGTH + 1)) {
            emit(stream, MINMEA_STREAM_OVERLONG, stream->line_start, end, NULL);
            return;
        }
    }

    /* Not over-long: the whole line, including this '\n', fits in line[]. */
    store_byte(stream, '\n');
    finish_sentence(stream, stream->line, stream->line_len, stream->line_start);
}

/* A sentence ended by '$' (or end of input) at stream offset end. */
static void cut_line(struct minmea_stream *stream, uint64_t end)
{
    enum minmea_stream_event_kind kind =
        stream->overlong ? MINMEA_STREAM_OVERLONG : MINMEA_STREAM_TRUNCATED;
    emit(stream, kind, stream->line_start, end, NULL);
}

void minmea_stream_init(struct minmea_stream *stream, bool strict,
                        minmea_stream_callback callback, void *ctx)
{
    memset(stream, 0, sizeof(*stream));
    stream->strict = strict;
    stream->callback = callback;
    stream->ctx = ctx;
}

void minmea_stream_feed(struct minmea_stream *stream, const void *data, size_t len)
{
    const unsigned char *p = data;

    for (size_t i = 0; i < len; i++) {
        unsigned char c = p[i];
        uint64_t at = stream->offset++;

        if (!stream->in_line) {
            if (c == '$') {
                stream->in_line = true;
                stream->overlong = false;
                stream->line_start = at;
                stream->line_len = 0;
                store_byte(stream, '$');
            }
            continue;
        }

        if (c == '\n') {
            close_line(stream, at + 1);
            stream->in_line = false;
            continue;
        }

        if (c == '$') {
            cut_line(stream, at);
            stream->overlong = false;
            stream->line_start = at;
            stream->line_len = 0;
            store_byte(stream, '$');
            continue;
        }

        /* Body byte of the open line.  The body counts the opening '$', so
         * after this byte it is (at - line_start + 1) bytes long; longer than
         * MINMEA_MAX_SENTENCE_LENGTH means over-long. */
        if ((size_t) (at - stream->line_start) >= MINMEA_MAX_SENTENCE_LENGTH)
            stream->overlong = true;
        store_byte(stream, (char) c);
    }
}

void minmea_stream_finish(struct minmea_stream *stream)
{
    if (stream->in_line)
        cut_line(stream, stream->offset);
    stream->in_line = false;
    stream->overlong = false;
    stream->line_len = 0;
}

const char *minmea_stream_kind_name(enum minmea_stream_event_kind kind)
{
    switch (kind) {
        case MINMEA_STREAM_SENTENCE: return "sentence";
        case MINMEA_STREAM_BAD_CHECKSUM: return "bad_checksum";
        case MINMEA_STREAM_MALFORMED: return "malformed";
        case MINMEA_STREAM_TRUNCATED: return "truncated";
        case MINMEA_STREAM_OVERLONG: return "overlong";
    }
    return "?";
}
