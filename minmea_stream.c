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

/* A sentence ended by '$' or by the end of input. */
static void emit_cut(struct minmea_stream *stream, uint64_t start, uint64_t end)
{
    enum minmea_stream_event_kind kind = MINMEA_STREAM_TRUNCATED;
    if (end - start > MINMEA_MAX_SENTENCE_LENGTH)
        kind = MINMEA_STREAM_OVERLONG;
    emit(stream, kind, start, end, NULL);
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

/*
 * Frame as many sentences as possible out of buf, whose first byte sits at
 * stream offset `at`.  Returns the number of bytes fully dealt with; anything
 * after that is the beginning of a sentence that is still open.
 */
static size_t scan(struct minmea_stream *stream, const char *buf, size_t len, uint64_t at)
{
    size_t i = 0;
    size_t used = 0;

    while (i < len) {
        if (buf[i] != '$') {
            used = ++i;
            continue;
        }

        size_t start = i;
        size_t j = i + 1;
        while (j < len && buf[j] != '\n' && buf[j] != '$')
            j++;
        if (j == len)
            break;

        if (buf[j] == '$') {
            emit_cut(stream, at + start, at + j);
            used = i = j;
            continue;
        }

        finish_sentence(stream, buf + start, j + 1 - start, at + start);
        used = i = j + 1;
    }
    return used;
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
    const char *p = data;

    while (len > 0) {
        if (stream->discard) {
            const char *nl = memchr(p, '\n', len);
            size_t n = nl ? (size_t) (nl - p) + 1 : len;
            p += n;
            len -= n;
            stream->offset += n;
            if (nl)
                stream->discard = false;
            continue;
        }

        if (stream->pending_len > 0) {
            size_t room = sizeof(stream->pending) - stream->pending_len;
            size_t take = len < room ? len : room;
            memcpy(stream->pending + stream->pending_len, p, take);
            stream->pending_len += take;
            stream->offset += take;
            p += take;
            len -= take;

            size_t used = scan(stream, stream->pending, stream->pending_len, stream->base);
            if (used == 0 && stream->pending_len == sizeof(stream->pending)) {
                /* A whole buffer without a line end: not NMEA, drop the line. */
                emit(stream, MINMEA_STREAM_OVERLONG, stream->base,
                     stream->base + stream->pending_len, NULL);
                used = stream->pending_len;
                stream->discard = true;
            }
            memmove(stream->pending, stream->pending + used, stream->pending_len - used);
            stream->pending_len -= used;
            stream->base += used;
            continue;
        }

        /* Nothing buffered: frame directly out of the caller's data. */
        size_t used = scan(stream, p, len, stream->offset);
        stream->offset += used;
        p += used;
        len -= used;
        if (len > 0) {
            size_t keep = len < sizeof(stream->pending) ? len : sizeof(stream->pending);
            memcpy(stream->pending, p, keep);
            stream->pending_len = keep;
            stream->base = stream->offset;
            stream->offset += len;
            len = 0;
        }
    }
}

void minmea_stream_finish(struct minmea_stream *stream)
{
    if (stream->pending_len > 0 && !stream->discard)
        emit_cut(stream, stream->base, stream->offset);
    stream->pending_len = 0;
    stream->discard = false;
    stream->base = stream->offset;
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
