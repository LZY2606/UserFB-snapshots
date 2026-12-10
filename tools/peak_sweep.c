/*
 * Peak/copy sweep for the streaming unpacker: feeds one stream with every
 * read size and every initial buffer size, reporting the worst peak and copy
 * ratio.  The stream mirrors the ops case: 34 MB total, ~10k small records,
 * a few snapshots up to 24 MiB of bin/str/ext payloads.
 *
 *   ./peak_sweep [--max-record N] [--reads ...]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <msgpack.h>
#include "alloc_meter_stats.h"
#include "stream_gen.h"

#define MiB (1024.0 * 1024.0)

typedef struct { size_t peak; size_t copied; size_t largest; size_t len; int ok; } row;

static row run(const stream_t* st, size_t init, size_t readmax, int flush_end)
{
    msgpack_unpacker* u;
    msgpack_unpacked res;
    msgpack_unpack_return ret = MSGPACK_UNPACK_CONTINUE;
    size_t pos = 0, idx = 0, k = 0, bad = 0;
    row r;
    rng_t rng;
    memset(&r, 0, sizeof r);

    am_reset_all();
    u = msgpack_unpacker_new(init);
    msgpack_unpacked_init(&res);
    rng.s = 0x9e3779b97f4a7c15ull;
    while (pos < st->len) {
        size_t n = rng_range(&rng, 1, readmax);
        if (n > st->len - pos) n = st->len - pos;
        while (k < st->count && st->ends[k] <= pos) ++k;
        if (flush_end && k < st->count && st->ends[k] < pos + n) n = st->ends[k] - pos;
        if (!msgpack_unpacker_reserve_buffer(u, n)) {
            fprintf(stderr, "reserve(%zu) failed at %zu\n", n, pos);
            return r;
        }
        (memcpy)(msgpack_unpacker_buffer(u), st->data + pos, n);
        msgpack_unpacker_buffer_consumed(u, n);
        pos += n;
        while ((ret = msgpack_unpacker_next(u, &res)) == MSGPACK_UNPACK_SUCCESS) {
            if (idx >= st->count || stream_check(st, idx, &res.data)) ++bad;
            ++idx;
        }
        if (ret < 0) break;
    }
    msgpack_unpacked_destroy(&res);
    msgpack_unpacker_free(u);
    {
        am_stats s = am_get();
        r.peak = s.peak;
        r.copied = s.copied;
        r.largest = st->largest;
        r.len = st->len;
        r.ok = (bad == 0 && ret != MSGPACK_UNPACK_PARSE_ERROR && idx == st->count);
    }
    return r;
}

int main(int argc, char** argv)
{
    static const size_t big_default[] = { 3500000, 12400000, 7100000, 9900000 };
    static const size_t at_default[] = { 300, 2600, 5200, 7900 };
    size_t records = 10000;
    size_t big[8], at[8];
    size_t nbig = 4;
    size_t i;
    stream_t st;
    row worst_peak = { 0 }, worst_copy = { 0 };
    size_t inits[] = { 1, 4096, 65536, MSGPACK_UNPACKER_RESERVE_SIZE, 1u << 20 };
    size_t reads[] = { 1, 7, 4096, 65536, 65536 * 2 };
    size_t ni = sizeof inits / sizeof inits[0];
    size_t nr = sizeof reads / sizeof reads[0];

    for (i = 0; i < nbig; ++i) { big[i] = big_default[i]; at[i] = at_default[i]; }
    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--max-record") && i + 1 < argc) {
            records = strtoul(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--big") && i + 1 < argc) {
            char* p = argv[++i];
            nbig = 0;
            while (*p && nbig < 8) {
                big[nbig] = strtoul(p, &p, 10); at[nbig] = (nbig + 1) * 1700; ++nbig;
                if (*p == ',') ++p;
            }
        }
    }

    fprintf(stderr, "building...\n");
    stream_build(&st, 77, records, big, at, nbig);
    fprintf(stderr, "built %.2f MiB\n", st.len / MiB);
    printf("stream %.2f MiB, largest record %.2f MiB\n",
           st.len / MiB, st.largest / MiB);
    printf("%8s %10s %8s %8s %10s %8s\n", "init", "read<= ", "peak MiB", "over", "copied", "per-byte");
    for (i = 0; i < ni; ++i) {
        size_t j;
        for (j = 0; j < nr; ++j) {
            row r = run(&st, inits[i], reads[j], 0);
            printf("%8zu %10zu %8.2f %8.2f %10zu %8.3f %s\n",
                   inits[i], reads[j], r.peak / MiB,
                   (r.peak - r.largest) / MiB,
                   r.copied, (double)r.copied / (double)r.len, r.ok ? "" : "BAD");
            if (r.ok && r.peak > worst_peak.peak) worst_peak = r;
            if (r.ok && (double)r.copied / r.len > (double)worst_copy.copied / (worst_copy.len ? worst_copy.len : 1))
                worst_copy = r;
        }
    }
    printf("worst peak %.2f MiB (largest + %.2f MiB), worst copies %.3f/byte\n",
           worst_peak.peak / MiB, (worst_peak.peak - worst_peak.largest) / MiB,
           (double)worst_copy.copied / worst_copy.len);
    stream_free(&st);
    return 0;
}
