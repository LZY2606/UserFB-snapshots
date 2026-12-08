/**
 * Copyright Amazon.com, Inc. or its affiliates. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0.
 */
#include <aws/event-stream/event_stream_reader.h>

#include <errno.h>
#include <unistd.h>

#define READER_DEFAULT_READ_SIZE (64 * 1024)

int aws_event_stream_reader_init(
    struct aws_event_stream_reader *reader,
    struct aws_allocator *alloc,
    const struct aws_event_stream_reader_options *options) {
    AWS_ZERO_STRUCT(*reader);
    reader->alloc = alloc;
    reader->options = *options;
    if (!reader->options.read_size) {
        reader->options.read_size = READER_DEFAULT_READ_SIZE;
    }

    struct aws_event_stream_streaming_decoder_options decoder_options = {
        .on_payload_segment = options->on_payload_segment,
        .on_prelude = options->on_prelude,
        .on_header = options->on_header,
        .on_complete = options->on_complete,
        .on_error = options->on_error,
        .user_data = options->user_data,
    };
    aws_event_stream_streaming_decoder_init_from_options(&reader->decoder, alloc, &decoder_options);

    /* message_buf is retained in the public struct layout for compatibility but
     * is no longer used to accumulate whole messages: bytes are pumped straight
     * into the streaming decoder, which only keeps the fixed-size prelude /
     * header-length / trailer scratch buffers and one header at a time. */
    return aws_byte_buf_init(&reader->message_buf, alloc, AWS_EVENT_STREAM_PRELUDE_LENGTH);
}

void aws_event_stream_reader_clean_up(struct aws_event_stream_reader *reader) {
    aws_event_stream_streaming_decoder_clean_up(&reader->decoder);
    aws_byte_buf_clean_up(&reader->message_buf);
}

static int s_report(struct aws_event_stream_reader *reader, int error_code, const char *message) {
    aws_raise_error(error_code);
    if (reader->options.on_error) {
        struct aws_event_stream_message_prelude prelude;
        AWS_ZERO_STRUCT(prelude);
        reader->options.on_error(&reader->decoder, &prelude, error_code, message, reader->options.user_data);
    }
    return AWS_OP_ERR;
}

int aws_event_stream_reader_feed(struct aws_event_stream_reader *reader, struct aws_byte_cursor data) {
    reader->bytes_consumed += data.len;

    /* The streaming decoder is designed to be fed arbitrary byte ranges: it
     * reassembles the fixed-width fields internally and reports payload data
     * through segment callbacks as it is parsed. Forward the caller's bytes
     * directly so memory use stays independent of message size and so that
     * chunk boundaries cannot affect decoding (the decoder's checksums are
     * computed over the wire bytes as they pass through its states). */
    struct aws_byte_buf input = aws_byte_buf_from_array(data.ptr, data.len);
    if (aws_event_stream_streaming_decoder_pump(&reader->decoder, &input)) {
        /* The decoder has already raised the matching error and invoked the
         * options->on_error callback with the real prelude. */
        return AWS_OP_ERR;
    }

    return AWS_OP_SUCCESS;
}

int aws_event_stream_reader_finish(struct aws_event_stream_reader *reader) {
    /* The decoder clears message_pos (and returns to s_start_state) only after
     * a complete message has passed its CRC and the on_complete callback ran.
     * A non-zero position therefore means the stream ended inside a message. */
    if (reader->decoder.message_pos != 0) {
        return s_report(reader, AWS_ERROR_EVENT_STREAM_BUFFER_LENGTH_MISMATCH, "stream ended inside a message");
    }
    return AWS_OP_SUCCESS;
}

int aws_event_stream_reader_consume_fd(struct aws_event_stream_reader *reader, int fd) {
    uint8_t *chunk = aws_mem_acquire(reader->alloc, reader->options.read_size);
    int result = AWS_OP_SUCCESS;

    for (;;) {
        ssize_t n = read(fd, chunk, reader->options.read_size);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            result = aws_raise_error(AWS_ERROR_UNKNOWN);
            break;
        }
        if (n == 0) {
            result = aws_event_stream_reader_finish(reader);
            break;
        }
        if (aws_event_stream_reader_feed(reader, aws_byte_cursor_from_array(chunk, (size_t)n))) {
            result = AWS_OP_ERR;
            break;
        }
    }

    aws_mem_release(reader->alloc, chunk);
    return result;
}
