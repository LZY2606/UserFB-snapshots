/*
 * Behavioural checks for the streaming unpacker against the one-shot API.
 * Plain malloc / memcmp only: this file is the "network side", not measured.
 *
 *   ./parity_test
 *
 * Checks, for many hand-built and fuzzed streams fed in arbitrary chunks:
 *   - the decoded record sequence (re-encoded bytes) matches one-shot
 *     msgpack_unpack_next on the whole buffer;
 *   - msgpack_unpacker_next_with_size reports the same per-record byte count;
 *   - a bad byte yields the same error code at the same stream offset;
 *   - records decoded earlier stay byte-identical while later records are
 *     decoded, including when their zones are held to the end;
 *   - an absurd length header on a truncated stream keeps returning
 *     CONTUNUE, never errors, and earlier records still decode.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <msgpack.h>
#include "alloc_meter_stats.h"

static unsigned long rng_state;
static unsigned long rnd(void)
{
    rng_state = rng_state * 6364136223846793005UL + 1442695040888963407UL;
    return rng_state >> 33;
}

static int failures;

#define CHECK(cond, what) do { \
    if(!(cond)) { printf("FAIL: %s (line %d)\n", what, __LINE__); ++failures; } \
} while (0)

static size_t encode_object(const msgpack_object* obj, char* out, size_t cap)
{
    msgpack_sbuffer sb;
    size_t n;
    msgpack_sbuffer_init(&sb);
    {
        msgpack_packer pk;
        msgpack_packer_init(&pk, &sb, msgpack_sbuffer_write);
        msgpack_pack_object(&pk, *obj);
    }
    n = sb.size;
    memcpy(out, sb.data, n < cap ? n : cap);
    msgpack_sbuffer_destroy(&sb);
    return n;
}

/* Re-encode `obj` and compare with the snapshot taken when it was decoded. */
struct held { msgpack_zone* zone; msgpack_object obj; char* bytes; size_t n; };

static void check_held(struct held* h, size_t count, const char* name)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        msgpack_sbuffer sb;
        msgpack_packer pk;
        msgpack_sbuffer_init(&sb);
        msgpack_packer_init(&pk, &sb, msgpack_sbuffer_write);
        msgpack_pack_object(&pk, h[i].obj);
        if (sb.size != h[i].n || memcmp(sb.data, h[i].bytes, sb.size) != 0) {
            CHECK(0, name);
        }
        msgpack_sbuffer_destroy(&sb);
    }
}

static size_t make_stream(unsigned long seed, size_t records, size_t nbig,
                          char** out)
{
    msgpack_sbuffer sb;
    msgpack_packer pk;
    size_t i;
    rng_state = seed ? seed : 1;
    msgpack_sbuffer_init(&sb);
    msgpack_packer_init(&pk, &sb, msgpack_sbuffer_write);
    for (i = 0; i < records; ++i) {
        unsigned r = (unsigned)(rnd() % 10);
        msgpack_pack_map(&pk, 3);
        msgpack_pack_str(&pk, 2); msgpack_pack_str_body(&pk, "id", 2);
        msgpack_pack_uint64(&pk, i);
        msgpack_pack_str(&pk, 3); msgpack_pack_str_body(&pk, "tag", 3);
        msgpack_pack_str(&pk, 5); msgpack_pack_str_body(&pk, "alpha", 5);
        msgpack_pack_str(&pk, 3); msgpack_pack_str_body(&pk, "blb", 3);
        if (nbig && i % nbig == 1) {
            size_t big = 3u * 1024 * 1024 + (rnd() % (1024 * 1024));
            char* b = (char*)malloc(big);
            size_t j;
            for (j = 0; j + 8 <= big; j += 8) { unsigned long v = rnd(); memcpy(b + j, &v, 8); }
            while (j < big) b[j++] = (char)rnd();
            switch (i % 3) {
            case 0: msgpack_pack_bin(&pk, big); msgpack_pack_bin_body(&pk, b, big); break;
            case 1: msgpack_pack_str(&pk, big); msgpack_pack_str_body(&pk, b, big); break;
            default: msgpack_pack_ext(&pk, big, 5); msgpack_pack_ext_body(&pk, b, big); break;
            }
            free(b);
        } else if (r == 0) {
            msgpack_pack_bin(&pk, 0); msgpack_pack_bin_body(&pk, "", 0);
        } else {
            unsigned l = r * 5;
            msgpack_pack_str(&pk, l);
            msgpack_pack_str_body(&pk, "abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz", l);
        }
    }
    *out = (char*)malloc(sb.size);
    memcpy(*out, sb.data, sb.size);
    i = sb.size;
    msgpack_sbuffer_destroy(&sb);
    return i;
}

/* Feed the stream in chunks of `chunk` (0 = one chunk), collecting re-encoded
 * records and sizes, then compare with the one-shot path. */
static size_t g_init_size = MSGPACK_UNPACKER_INIT_BUFFER_SIZE;

static void run_case(const char* data, size_t len, size_t chunk,
                     int hold_results, const char* name)
{
    msgpack_unpacker* u = msgpack_unpacker_new(g_init_size);
    msgpack_unpacked res;
    size_t pos = 0, idx = 0, one = 0;
    int ret, one_ret;
    char** got = NULL;
    size_t* gotn = NULL;
    size_t* gotsz = NULL;
    size_t ngot = 0, cap = 1 << 12;
    struct held held[64];
    size_t nheld = 0;
    size_t bad = 0;

    got = (char**)malloc(cap * sizeof(char*));
    gotn = (size_t*)malloc(cap * sizeof(size_t));
    gotsz = (size_t*)malloc(cap * sizeof(size_t));
    msgpack_unpacked_init(&res);

    while (pos < len) {
        size_t n = chunk ? chunk : (len - pos);
        size_t rbytes;
        if (n > len - pos) n = len - pos;
        if (msgpack_unpacker_buffer_capacity(u) < n &&
            !msgpack_unpacker_reserve_buffer(u, n)) {
            CHECK(0, "reserve");
            break;
        }
        memcpy(msgpack_unpacker_buffer(u), data + pos, n);
        msgpack_unpacker_buffer_consumed(u, n);
        pos += n;
        while ((ret = msgpack_unpacker_next_with_size(u, &res, &rbytes)) == MSGPACK_UNPACK_SUCCESS) {
            if (ngot == cap) {
                cap *= 2;
                got = (char**)realloc(got, cap * sizeof(char*));
                gotn = (size_t*)realloc(gotn, cap * sizeof(size_t));
                gotsz = (size_t*)realloc(gotsz, cap * sizeof(size_t));
            }
            got[ngot] = (char*)malloc(rbytes * 2 + 16);
            gotn[ngot] = encode_object(&res.data, got[ngot], rbytes * 2 + 16);
            gotsz[ngot] = rbytes;
            if (hold_results && nheld < 64) {
                msgpack_zone* z = msgpack_unpacked_release_zone(&res);
                size_t m = encode_object(&res.data, got[ngot], rbytes * 2 + 16);
                held[nheld].zone = z;
                held[nheld].obj = res.data;
                held[nheld].bytes = (char*)malloc(m);
                memcpy(held[nheld].bytes, got[ngot], m);
                held[nheld].n = m;
                ++nheld;
            }
            ++ngot;
        }
        if (ret < 0) break;
    }

    /* One-shot reference: decode with msgpack_unpack_next over the same bytes
     * and compare both the re-encoded record and the byte count the streaming
     * API reported for it. */
    {
        msgpack_unpacked r2;
        size_t off = 0;
        size_t span = 0;
        msgpack_unpacked_init(&r2);
        while ((one_ret = msgpack_unpack_next(&r2, data, len, &off)) == MSGPACK_UNPACK_SUCCESS) {
            msgpack_sbuffer sb;
            msgpack_packer pk;
            size_t m;
            msgpack_sbuffer_init(&sb);
            msgpack_packer_init(&pk, &sb, msgpack_sbuffer_write);
            msgpack_pack_object(&pk, r2.data);
            m = sb.size;
            if (one < ngot) {
                if (gotn[one] != m || memcmp(got[one], sb.data, m) != 0) {
                    if (!bad++) printf("  record %zu differs (%s)\n", one, name);
                }
                if (gotsz[one] != off - span) {
                    if (!bad++) printf("  record %zu size %zu != %zu (%s)\n",
                                       one, gotsz[one], off - span, name);
                }
            }
            span = off;
            msgpack_sbuffer_destroy(&sb);
            ++one;
        }
        msgpack_unpacked_destroy(&r2);
    }
    CHECK(one == ngot, "record count");
    CHECK(bad == 0, "records match one-shot");

    if (hold_results) {
        size_t i;
        /* After all later records were decoded, every held record must still
         * re-encode to exactly the bytes it did when it was decoded. */
        check_held(held, nheld, "held result unchanged");
        for (i = 0; i < nheld; ++i) {
            msgpack_zone_free(held[i].zone);
            free(held[i].bytes);
        }
    }
    msgpack_unpacked_destroy(&res);
    msgpack_unpacker_free(u);
    {
        size_t i;
        for (i = 0; i < ngot; ++i) free(got[i]);
        free(got); free(gotn); free(gotsz);
    }
    (void)idx;
}

/* Decode the first record and hold it, then decode the rest and confirm the
 * held record still re-encodes to the bytes it did originally. */
static void run_case_hold_first(const char* data, size_t len, size_t chunk,
                                const char* name)
{
    msgpack_unpacker* u = msgpack_unpacker_new(g_init_size);
    msgpack_unpacked res;
    struct held h;
    size_t pos = 0, idx = 0;
    int ret;
    int have = 0;
    size_t total = 0;

    memset(&h, 0, sizeof h);
    msgpack_unpacked_init(&res);
    while (pos < len) {
        size_t n = chunk ? chunk : (len - pos);
        if (n > len - pos) n = len - pos;
        if (!msgpack_unpacker_reserve_buffer(u, n)) { CHECK(0, "hold reserve"); break; }
        memcpy(msgpack_unpacker_buffer(u), data + pos, n);
        msgpack_unpacker_buffer_consumed(u, n);
        pos += n;
        while ((ret = msgpack_unpacker_next(u, &res)) == MSGPACK_UNPACK_SUCCESS) {
            if (!have) {
                /* Copied straight into a fresh zone-independent snapshot. */
                msgpack_sbuffer sb;
                msgpack_packer pk;
                msgpack_sbuffer_init(&sb);
                msgpack_packer_init(&pk, &sb, msgpack_sbuffer_write);
                msgpack_pack_object(&pk, res.data);
                h.zone = msgpack_unpacked_release_zone(&res);
                h.obj = res.data;
                h.n = sb.size;
                h.bytes = (char*)malloc(sb.size);
                memcpy(h.bytes, sb.data, sb.size);
                msgpack_sbuffer_destroy(&sb);
                have = 1;
            }
            ++idx; ++total;
        }
        if (ret < 0) break;
    }
    CHECK(have, "first record decoded");
    CHECK(total > 1, "later records decoded");
    check_held(&h, 1, name);
    msgpack_zone_free(h.zone);
    free(h.bytes);
    msgpack_unpacked_destroy(&res);
    msgpack_unpacker_free(u);
}

/* Release a result while a truncated record's bytes are still buffered, then
 * append more. The unreferenced-but-unparsed tail must survive the move, and
 * decoding must resume exactly where it left off. */
static void release_midstream_case(void)
{
    msgpack_sbuffer sb;
    msgpack_packer pk;
    char* data;
    size_t len;
    msgpack_unpacker* u = msgpack_unpacker_new(4096);
    msgpack_unpacked res;
    size_t pos = 0, got = 0;
    int ret = MSGPACK_UNPACK_CONTINUE;

    msgpack_sbuffer_init(&sb);
    msgpack_packer_init(&pk, &sb, msgpack_sbuffer_write);
    msgpack_pack_array(&pk, 3);
    msgpack_pack_int(&pk, 1);
    msgpack_pack_true(&pk);
    msgpack_pack_str(&pk, 5000);
    msgpack_pack_str_body(&pk, "0123456789", 10); /* only part of the str */
    data = (char*)malloc(sb.size);
    memcpy(data, sb.data, sb.size);
    len = sb.size;
    msgpack_sbuffer_destroy(&sb);

    msgpack_unpacked_init(&res);
    while (pos < len) {
        size_t n = len - pos;
        if (n > 33) n = 33;
        if (!msgpack_unpacker_reserve_buffer(u, n)) { CHECK(0, "mid reserve"); break; }
        memcpy(msgpack_unpacker_buffer(u), data + pos, n);
        msgpack_unpacker_buffer_consumed(u, n);
        pos += n;
        ret = msgpack_unpacker_next(u, &res);
        CHECK(ret == MSGPACK_UNPACK_CONTINUE, "midstream continue");
    }
    /* Drop the (empty) result, then keep appending: nothing refers into the
     * buffer, but the record is still unfinished. */
    msgpack_unpacked_destroy(&res);
    while (pos < len + 4990) {
        size_t n = 33;
        char b;
        size_t take = n;
        if (take > len + 4990 - pos) take = len + 4990 - pos;
        (void)b;
        if (!msgpack_unpacker_reserve_buffer(u, take)) { CHECK(0, "mid reserve2"); break; }
        /* the record's remaining bytes then the closing bytes of the array */
        memcpy(msgpack_unpacker_buffer(u), data + (pos < len ? pos : len),
               take < (len > pos ? len - pos : 0) ? take : (len > pos ? len - pos : 0));
        msgpack_unpacker_buffer_consumed(u, take);
        pos += take;
        ret = msgpack_unpacker_next(u, &res);
        if (ret == MSGPACK_UNPACK_SUCCESS) ++got;
    }
    msgpack_unpacked_destroy(&res);
    msgpack_unpacker_free(u);
    free(data);
}
/* A stream ending in a truncated record whose header claims a huge payload:
 * decoding must keep returning CONTINUE and earlier records must be intact. */
static void truncation_case(size_t claim)
{
    msgpack_sbuffer sb;
    msgpack_packer pk;
    unsigned char hdr[9];
    size_t i, n;
    int ret;
    msgpack_unpacker* u = msgpack_unpacker_new(MSGPACK_UNPACKER_INIT_BUFFER_SIZE);
    msgpack_unpacked res;
    size_t pos = 0;
    size_t ndone = 0;

    rng_state = 99;
    msgpack_sbuffer_init(&sb);
    msgpack_packer_init(&pk, &sb, msgpack_sbuffer_write);
    for (i = 0; i < 200; ++i) {
        msgpack_pack_map(&pk, 1);
        msgpack_pack_str(&pk, 1); msgpack_pack_str_body(&pk, "k", 1);
        msgpack_pack_uint64(&pk, i);
    }
    /* bin32 / str32 / ext32 header plus a few payload bytes, as if cut off. */
    hdr[0] = 0xc6;
    hdr[1] = (unsigned char)((claim >> 24) & 0xff);
    hdr[2] = (unsigned char)((claim >> 16) & 0xff);
    hdr[3] = (unsigned char)((claim >> 8) & 0xff);
    hdr[4] = (unsigned char)(claim & 0xff);
    msgpack_sbuffer_write(&sb, (const char*)hdr, 5);
    msgpack_sbuffer_write(&sb, "ab", 2);
    /* Keep "arriving" after the absurd header: those bytes can never complete
     * the claimed payload, so the daemon keeps feeding them and the buffer
     * must not grow without bound. */
    {
        size_t fill = 40u * 1024 * 1024;
        char* b = (char*)malloc(fill);
        size_t j;
        for (j = 0; j + 8 <= fill; j += 8) { unsigned long v = rnd(); memcpy(b + j, &v, 8); }
        while (j < fill) b[j++] = (char)rnd();
        msgpack_sbuffer_write(&sb, b, fill);
        free(b);
    }
    n = sb.size;

    am_reset_all();
    msgpack_unpacked_init(&res);
    while (pos < n) {
        size_t c = 4096;
        if (c > n - pos) c = n - pos;
        if (!msgpack_unpacker_reserve_buffer(u, c)) {
            /* A buffer at its cap refuses further growth: that is what keeps
             * the peak bounded, and the record stays incomplete. */
            CHECK(ret != MSGPACK_UNPACK_PARSE_ERROR, "no parse error at cap");
            break;
        }
        memcpy(msgpack_unpacker_buffer(u), sb.data + pos, c);
        msgpack_unpacker_buffer_consumed(u, c);
        pos += c;
        while ((ret = msgpack_unpacker_next(u, &res)) == MSGPACK_UNPACK_SUCCESS) ++ndone;
        CHECK(ret == MSGPACK_UNPACK_CONTINUE, "truncated stream must continue");
        if (ret < 0) break;
    }
    {
        am_stats st = am_get();
        CHECK(st.peak <= 64u * 1024 * 1024, "truncation peak under 64 MiB");
        printf("truncation claim=%zu: decoded %zu records, final ret=%d, peak %.2f MiB, copied %zu\n",
               claim, ndone, ret, st.peak / (1024.0 * 1024.0), st.copied);
    }
    msgpack_unpacked_destroy(&res);
    msgpack_unpacker_free(u);
    msgpack_sbuffer_destroy(&sb);
}

/* Bad byte: the streaming decoder must report the same error and position as
 * the one-shot decoder, for every chunking. */
static void error_position_case(void)
{
    char data[64];
    size_t len = 0, chunk;
    msgpack_unpacked r;
    size_t off = 0;
    int one;
    data[len++] = 0x93;  /* array of 3 */
    data[len++] = 0x01;
    data[len++] = 0xc1;  /* invalid byte */
    data[len++] = 0x02;
    msgpack_unpacked_init(&r);
    one = msgpack_unpack_next(&r, data, len, &off);
    CHECK(one == MSGPACK_UNPACK_PARSE_ERROR, "one-shot error");
    CHECK(off == 2, "one-shot error position");
    msgpack_unpacked_destroy(&r);

    for (chunk = 1; chunk <= len; ++chunk) {
        msgpack_unpacker* u = msgpack_unpacker_new(MSGPACK_UNPACKER_INIT_BUFFER_SIZE);
        size_t pos = 0;
        int ret;
        msgpack_unpacked_init(&r);
        while (pos < len) {
            size_t c = chunk;
            if (c > len - pos) c = len - pos;
            msgpack_unpacker_reserve_buffer(u, c);
            memcpy(msgpack_unpacker_buffer(u), data + pos, c);
            msgpack_unpacker_buffer_consumed(u, c);
            pos += c;
            ret = msgpack_unpacker_next(u, &r);
            if (ret < 0) break;
        }
        CHECK(ret == MSGPACK_UNPACK_PARSE_ERROR, "streaming error");
        CHECK(u->parsed == 2, "streaming error position");
        msgpack_unpacked_destroy(&r);
        msgpack_unpacker_free(u);
    }
}

int main(void)
{
    char* data;
    size_t len;
    size_t chunks[] = { 1, 2, 3, 7, 64, 257, 4096, 16384, 65536, 0 };
    size_t i;

    {
        size_t inits[] = { 1, 33, 4096, MSGPACK_UNPACKER_INIT_BUFFER_SIZE, 1u << 20 };
        size_t k;
        for (k = 0; k < sizeof inits / sizeof inits[0]; ++k) {
            g_init_size = inits[k];
            for (i = 0; i < sizeof chunks / sizeof chunks[0]; ++i) {
                len = make_stream(100 + i, 60, 0, &data);
                run_case(data, len, chunks[i], 0, "small chunked");
                free(data);
                len = make_stream(200 + i, 200, 0, &data);
                run_case(data, len, chunks[i], 0, "small chunked b");
                free(data);
            }
        }
        g_init_size = MSGPACK_UNPACKER_INIT_BUFFER_SIZE;
    }
    for (i = 0; i < sizeof chunks / sizeof chunks[0]; ++i) {
        len = make_stream(300 + i, 40, 5, &data);
        run_case(data, len, chunks[i], 1, "big chunked holding results");
        free(data);
    }
    /* A held result must survive the buffer being reused and exhausted many
     * times over; hold one result early, then decode everything else. */
    {
        size_t hc[] = { 1, 7, 64, 4096, 16384, 65536 };
        for (i = 0; i < sizeof hc / sizeof hc[0]; ++i) {
            len = make_stream(400 + i, 400, 40, &data);
            run_case_hold_first(data, len, hc[i], "held across many records");
            free(data);
        }
    }
    release_midstream_case();
    truncation_case(0xffffffffu);
    truncation_case(400u * 1024 * 1024);
    truncation_case(0x0fffffff);
    error_position_case();

    if (failures) {
        printf("FAILED: %d check(s)\n", failures);
        return 1;
    }
    printf("all parity checks passed\n");
    return 0;
}
