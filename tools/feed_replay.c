/*
 * Replays a captured-like telemetry stream into msgpack_unpacker the way the
 * ingest daemon does: whatever the socket returns is appended with
 * reserve_buffer/buffer_consumed and every complete record is pulled with
 * msgpack_unpacker_next.  Prints decoding results and heap figures for the
 * library side.
 *
 *   ./feed_replay [--seed N] [--max-chunk N]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <msgpack.h>
#include "alloc_meter_stats.h"
#include "stream_gen.h"

#define MiB (1024.0 * 1024.0)

int main(int argc, char** argv)
{
    uint64_t seed = 20261209;
    size_t max_chunk = 16384;
    static const size_t big[] = { 3500000, 12400000, 7100000, 9900000 };
    static const size_t at[]  = { 300, 2600, 5200, 7900 };
    stream_t st;
    rng_t r;
    msgpack_unpacker* u;
    msgpack_unpacked res;
    msgpack_unpack_return ret = MSGPACK_UNPACK_CONTINUE;
    size_t pos = 0, idx = 0, k = 0, bad = 0, parse_err = 0;
    unsigned char* flush;
    am_stats s;
    int i;

    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--seed")) seed = strtoull(argv[i + 1], NULL, 10);
        else if (!strcmp(argv[i], "--max-chunk")) max_chunk = strtoul(argv[i + 1], NULL, 10);
    }
    stream_build(&st, seed, 10000, big, at, sizeof big / sizeof big[0]);
    r.s = seed * 2654435761u + 1;
    flush = (unsigned char*)am_raw_malloc(st.count);
    for (k = 0; k < st.count; ++k) flush[k] = (unsigned char)(rng_next(&r) & 1);
    k = 0;

    am_reset_all();
    u = msgpack_unpacker_new(MSGPACK_UNPACKER_INIT_BUFFER_SIZE);
    msgpack_unpacked_init(&res);
    while (pos < st.len) {
        size_t n = rng_range(&r, 1, max_chunk);
        if (n > st.len - pos) n = st.len - pos;
        while (k < st.count && st.ends[k] <= pos) ++k;
        /* the sender flushes after some records: the read ends right there */
        if (k < st.count && st.ends[k] < pos + n && flush[k]) n = st.ends[k] - pos;
        if (msgpack_unpacker_buffer_capacity(u) < n &&
            !msgpack_unpacker_reserve_buffer(u, n)) {
            fprintf(stderr, "reserve_buffer(%zu) failed at offset %zu\n", n, pos);
            return 2;
        }
        (memcpy)(msgpack_unpacker_buffer(u), st.data + pos, n);
        msgpack_unpacker_buffer_consumed(u, n);
        pos += n;
        while ((ret = msgpack_unpacker_next(u, &res)) == MSGPACK_UNPACK_SUCCESS) {
            if (idx >= st.count || stream_check(&st, idx, &res.data)) ++bad;
            ++idx;
        }
        if (ret < 0) { ++parse_err; break; }
    }
    msgpack_unpacked_destroy(&res);
    msgpack_unpacker_free(u);
    s = am_get();

    printf("records        : decoded %zu / expected %zu, mismatches %zu, parse errors %zu\n",
           idx, st.count, bad, parse_err);
    printf("stream bytes   : %zu (max read %zu)\n", st.len, max_chunk);
    printf("largest record : %zu bytes (%.2f MiB)\n", st.largest, st.largest / MiB);
    printf("peak heap      : %zu bytes (%.2f MiB, largest record + %.2f MiB)\n",
           s.peak, s.peak / MiB, ((double)s.peak - (double)st.largest) / MiB);
    printf("copied bytes   : %zu (%.3f per stream byte)\n", s.copied, (double)s.copied / (double)st.len);
    printf("allocations    : %zu (%.2f MiB requested), leaked %zu bytes\n",
           s.allocs, s.allocated / MiB, s.live);
    i = (bad || parse_err || idx != st.count) ? 1 : 0;
    am_raw_free(flush);
    stream_free(&st);
    return i;
}
