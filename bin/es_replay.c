/**
 * Replays a recorded event stream into aws_event_stream_streaming_decoder the way a network
 * client would: the file is handed to the decoder in fixed-size chunks.
 *
 *   es_replay [--chunk N] FILE      (N = 0 means the whole file in one call)
 *
 * Prints one line per prelude / header / completed message and a final summary line.
 */
#include <aws/checksums/crc.h>
#include <aws/common/encoding.h>
#include <aws/event-stream/event_stream.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct replay_state {
    size_t messages;
    size_t headers;
    uint64_t payload_bytes;
    uint32_t payload_crc;
    int failed;
};

static void s_on_payload_segment(
    struct aws_event_stream_streaming_decoder *decoder,
    struct aws_byte_buf *data,
    int8_t final_segment,
    void *user_data) {
    (void)decoder;
    (void)final_segment;
    struct replay_state *st = user_data;
    st->payload_bytes += data->len;
    st->payload_crc = aws_checksums_crc32(data->buffer, (int)data->len, st->payload_crc);
}

static void s_on_prelude(
    struct aws_event_stream_streaming_decoder *decoder,
    struct aws_event_stream_message_prelude *prelude,
    void *user_data) {
    (void)decoder;
    struct replay_state *st = user_data;
    st->headers = 0;
    st->payload_bytes = 0;
    st->payload_crc = 0;
    printf("prelude total=%" PRIu32 " headers_len=%" PRIu32 "\n", prelude->total_len, prelude->headers_len);
}

static void s_on_header(
    struct aws_event_stream_streaming_decoder *decoder,
    struct aws_event_stream_message_prelude *prelude,
    struct aws_event_stream_header_value_pair *header,
    void *user_data) {
    (void)decoder;
    (void)prelude;
    struct replay_state *st = user_data;
    st->headers++;
    printf("  header %.*s type=%d len=%u\n", (int)header->header_name_len, header->header_name,
           (int)header->header_value_type, (unsigned)header->header_value_len);
}

static void s_on_complete(struct aws_event_stream_streaming_decoder *decoder, uint32_t message_crc, void *user_data) {
    (void)decoder;
    struct replay_state *st = user_data;
    st->messages++;
    printf("message #%zu crc=0x%08" PRIx32 " headers=%zu payload=%" PRIu64 " payload_crc32=0x%08" PRIx32 "\n",
           st->messages, message_crc, st->headers, st->payload_bytes, st->payload_crc);
}

static void s_on_error(
    struct aws_event_stream_streaming_decoder *decoder,
    struct aws_event_stream_message_prelude *prelude,
    int error_code,
    const char *message,
    void *user_data) {
    (void)decoder;
    (void)prelude;
    struct replay_state *st = user_data;
    st->failed = 1;
    printf("error %s: %s\n", aws_error_debug_str(error_code), message);
}

int main(int argc, char **argv) {
    size_t chunk = 0;
    const char *path = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--chunk") == 0 && i + 1 < argc) {
            chunk = (size_t)strtoull(argv[++i], NULL, 10);
        } else {
            path = argv[i];
        }
    }
    if (!path) {
        fprintf(stderr, "usage: es_replay [--chunk N] FILE\n");
        return 2;
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 2;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = malloc(size > 0 ? (size_t)size : 1);
    if (size > 0 && fread(data, 1, (size_t)size, f) != (size_t)size) {
        perror("read");
        return 2;
    }
    fclose(f);

    struct aws_allocator *alloc = aws_default_allocator();
    aws_event_stream_library_init(alloc);

    struct replay_state st;
    memset(&st, 0, sizeof(st));
    struct aws_event_stream_streaming_decoder decoder;
    struct aws_event_stream_streaming_decoder_options options = {
        .on_payload_segment = s_on_payload_segment,
        .on_prelude = s_on_prelude,
        .on_header = s_on_header,
        .on_complete = s_on_complete,
        .on_error = s_on_error,
        .user_data = &st,
    };
    aws_event_stream_streaming_decoder_init_from_options(&decoder, alloc, &options);

    size_t step = chunk ? chunk : (size_t)size;
    int rc = 0;
    for (size_t off = 0; off < (size_t)size && !rc; off += step) {
        size_t n = (size_t)size - off < step ? (size_t)size - off : step;
        struct aws_byte_buf buf = aws_byte_buf_from_array(data + off, n);
        rc = aws_event_stream_streaming_decoder_pump(&decoder, &buf);
    }
    if (rc && !st.failed) {
        printf("error %s\n", aws_error_debug_str(aws_last_error()));
    }
    printf("%s: chunk=%zu messages=%zu bytes=%ld\n", rc ? "FAILED" : "ok", chunk, st.messages, size);

    aws_event_stream_streaming_decoder_clean_up(&decoder);
    free(data);
    return rc ? 1 : 0;
}
