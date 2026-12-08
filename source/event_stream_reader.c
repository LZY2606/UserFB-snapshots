/**
 * Copyright Amazon.com, Inc. or its affiliates. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0.
 */
#include <aws/event-stream/event_stream_reader.h>

#include <aws/checksums/crc.h>
#include <aws/common/encoding.h>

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

    while (data.len) {
        /* read the prelude first so the message length can be validated before buffering the body. */
        if (reader->message_buf.len < AWS_EVENT_STREAM_PRELUDE_LENGTH) {
            size_t to_copy = aws_min_size(data.len, AWS_EVENT_STREAM_PRELUDE_LENGTH - reader->message_buf.len);
            struct aws_byte_cursor prelude_part = aws_byte_cursor_advance(&data, to_copy);
            if (aws_byte_buf_append_dynamic(&reader->message_buf, &prelude_part)) {
                return AWS_OP_ERR;
            }

            if (reader->message_buf.len < AWS_EVENT_STREAM_PRELUDE_LENGTH) {
                return AWS_OP_SUCCESS;
            }

            const uint8_t *prelude = reader->message_buf.buffer;
            uint32_t computed_crc = aws_checksums_crc32(prelude, 8, 0);
            if (computed_crc != aws_read_u32(prelude + 8)) {
                return s_report(reader, AWS_ERROR_EVENT_STREAM_PRELUDE_CHECKSUM_FAILURE, "prelude CRC mismatch");
            }

            reader->current_message_len = aws_read_u32(prelude);
            if (reader->current_message_len > AWS_EVENT_STREAM_MAX_MESSAGE_SIZE) {
                return s_report(
                    reader, AWS_ERROR_EVENT_STREAM_MESSAGE_FIELD_SIZE_EXCEEDED, "Maximum message field size exceeded");
            }
            if (reader->current_message_len < AWS_EVENT_STREAM_PRELUDE_LENGTH + AWS_EVENT_STREAM_TRAILER_LENGTH) {
                return s_report(reader, AWS_ERROR_EVENT_STREAM_BUFFER_LENGTH_MISMATCH, "Message length too short");
            }
        }

        if (reader->message_buf.len < reader->current_message_len) {
            size_t to_copy = aws_min_size(data.len, reader->current_message_len - reader->message_buf.len);
            struct aws_byte_cursor body_part = aws_byte_cursor_advance(&data, to_copy);
            if (aws_byte_buf_append_dynamic(&reader->message_buf, &body_part)) {
                return AWS_OP_ERR;
            }
        }

        if (reader->message_buf.len == reader->current_message_len) {
            int err = aws_event_stream_streaming_decoder_pump(&reader->decoder, &reader->message_buf);
            aws_byte_buf_reset(&reader->message_buf, false);
            reader->current_message_len = 0;
            if (err) {
                return AWS_OP_ERR;
            }
        }
    }

    return AWS_OP_SUCCESS;
}

int aws_event_stream_reader_finish(struct aws_event_stream_reader *reader) {
    if (reader->message_buf.len != 0) {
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
