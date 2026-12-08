#ifndef AWS_EVENT_STREAM_READER_H_
#define AWS_EVENT_STREAM_READER_H_
/**
 * Copyright Amazon.com, Inc. or its affiliates. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0.
 */
#include <aws/event-stream/event_stream.h>

AWS_PUSH_SANE_WARNING_LEVEL

/**
 * Reads an event stream from a file descriptor (socket, pipe or file) and dispatches the decoded
 * messages through the same callbacks as aws_event_stream_streaming_decoder.
 */
struct aws_event_stream_reader_options {
    /* bytes requested per read() call; 0 selects the default (64 KiB). */
    size_t read_size;
    aws_event_stream_process_on_payload_segment_fn *on_payload_segment;
    aws_event_stream_prelude_received_fn *on_prelude;
    aws_event_stream_header_received_fn *on_header;
    aws_event_stream_on_complete_fn *on_complete;
    aws_event_stream_on_error_fn *on_error;
    void *user_data;
};

struct aws_event_stream_reader {
    struct aws_allocator *alloc;
    struct aws_event_stream_streaming_decoder decoder;
    struct aws_event_stream_reader_options options;
    struct aws_byte_buf message_buf;
    uint32_t current_message_len;
    uint64_t bytes_consumed;
};

AWS_EXTERN_C_BEGIN

AWS_EVENT_STREAM_API int aws_event_stream_reader_init(
    struct aws_event_stream_reader *reader,
    struct aws_allocator *alloc,
    const struct aws_event_stream_reader_options *options);

AWS_EVENT_STREAM_API void aws_event_stream_reader_clean_up(struct aws_event_stream_reader *reader);

/* Feeds bytes that were obtained elsewhere (e.g. from a socket callback). */
AWS_EVENT_STREAM_API int aws_event_stream_reader_feed(
    struct aws_event_stream_reader *reader,
    struct aws_byte_cursor data);

/* Reads fd until EOF, feeding everything; fails if the stream ends in the middle of a message. */
AWS_EVENT_STREAM_API int aws_event_stream_reader_consume_fd(struct aws_event_stream_reader *reader, int fd);

/* Returns AWS_OP_ERR (AWS_ERROR_EVENT_STREAM_BUFFER_LENGTH_MISMATCH) if a message is incomplete. */
AWS_EVENT_STREAM_API int aws_event_stream_reader_finish(struct aws_event_stream_reader *reader);

AWS_EXTERN_C_END
AWS_POP_SANE_WARNING_LEVEL

#endif /* AWS_EVENT_STREAM_READER_H_ */
