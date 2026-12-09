/* Builds the replay stream and checks decoded records.  Plain malloc here:
 * this file is the "network side", it is not counted. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stream_gen.h"

uint64_t rng_next(rng_t* r)
{
    uint64_t x = r->s;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    return r->s = x;
}

size_t rng_range(rng_t* r, size_t lo, size_t hi)
{
    return lo + (size_t)(rng_next(r) % (uint64_t)(hi - lo + 1));
}

static void fill(rng_t* r, char* p, size_t n)
{
    size_t i = 0;
    while (i + 8 <= n) { uint64_t v = rng_next(r); memcpy(p + i, &v, 8); i += 8; }
    while (i < n) { p[i++] = (char)rng_next(r); }
}

static void key(msgpack_packer* pk, const char* k)
{
    msgpack_pack_str(pk, strlen(k));
    msgpack_pack_str_body(pk, k, strlen(k));
}

static void small_record(msgpack_packer* pk, rng_t* r, uint64_t seq)
{
    char host[32];
    unsigned i, ntags = (unsigned)rng_range(r, 0, 4);
    int64_t ts[1];
    msgpack_pack_map(pk, 7);
    key(pk, "seq");  msgpack_pack_uint64(pk, seq);
    key(pk, "host");
    snprintf(host, sizeof host, "edge-%02u.rack-%u", (unsigned)rng_range(r, 0, 63), (unsigned)rng_range(r, 1, 9));
    msgpack_pack_str(pk, strlen(host)); msgpack_pack_str_body(pk, host, strlen(host));
    key(pk, "lvl");  msgpack_pack_int64(pk, (int64_t)rng_range(r, 0, 70000) - 35000);
    key(pk, "at");
    ts[0] = (int64_t)(1700000000ull + seq);
    msgpack_pack_ext(pk, 8, -1); msgpack_pack_ext_body(pk, ts, 8);
    key(pk, "tags");
    msgpack_pack_array(pk, ntags);
    for (i = 0; i < ntags; ++i) {
        size_t l = rng_range(r, 1, 40);
        char t[48];
        fill(r, t, l);
        msgpack_pack_str(pk, l); msgpack_pack_str_body(pk, t, l);
    }
    key(pk, "v");    msgpack_pack_double(pk, (double)(rng_next(r) % 100000) / 7.0);
    key(pk, "meta");
    switch (rng_range(r, 0, 3)) {
    case 0: msgpack_pack_nil(pk); break;
    case 1: msgpack_pack_true(pk); break;
    case 2: {
        char b[300];
        size_t l = rng_range(r, 0, 300);
        fill(r, b, l);
        msgpack_pack_map(pk, 1); key(pk, "raw");
        msgpack_pack_bin(pk, l); msgpack_pack_bin_body(pk, b, l);
        break; }
    default: {
        char b[40];
        size_t l = rng_range(r, 1, 33);
        fill(r, b, l);
        msgpack_pack_ext(pk, l, 3); msgpack_pack_ext_body(pk, b, l);
        break; }
    }
}

static void big_record(msgpack_packer* pk, rng_t* r, uint64_t seq, size_t n)
{
    char* b = (char*)malloc(n ? n : 1);
    fill(r, b, n);
    msgpack_pack_map(pk, 4);
    key(pk, "seq");   msgpack_pack_uint64(pk, seq);
    key(pk, "kind");  key(pk, "snapshot");
    key(pk, "codec"); key(pk, (seq % 2) ? "zstd" : "raw");
    key(pk, "blob");
    switch (seq % 3) {
    case 0: msgpack_pack_bin(pk, n); msgpack_pack_bin_body(pk, b, n); break;
    case 1: msgpack_pack_str(pk, n); msgpack_pack_str_body(pk, b, n); break;
    default: msgpack_pack_ext(pk, n, 7); msgpack_pack_ext_body(pk, b, n); break;
    }
    free(b);
}

void stream_build(stream_t* st, uint64_t seed, size_t nsmall,
                  const size_t* big, const size_t* at, size_t nbig)
{
    msgpack_sbuffer sb;
    msgpack_packer pk;
    rng_t r;
    size_t i, j, cap = nsmall + nbig + 1;
    r.s = seed ? seed : 88172645463325252ull;
    msgpack_sbuffer_init(&sb);
    msgpack_packer_init(&pk, &sb, msgpack_sbuffer_write);
    st->ends = (size_t*)malloc(cap * sizeof(size_t));
    st->count = 0;
    st->largest = 0;
    for (i = 0; i < nsmall; ++i) {
        size_t before = sb.size;
        small_record(&pk, &r, st->count);
        st->ends[st->count++] = sb.size;
        if (sb.size - before > st->largest) st->largest = sb.size - before;
        for (j = 0; j < nbig; ++j) {
            if (at[j] == i) {
                before = sb.size;
                big_record(&pk, &r, st->count, big[j]);
                st->ends[st->count++] = sb.size;
                if (sb.size - before > st->largest) st->largest = sb.size - before;
            }
        }
    }
    st->data = msgpack_sbuffer_release(&sb);
    st->len = st->ends[st->count - 1];
    msgpack_sbuffer_destroy(&sb);
}

void stream_free(stream_t* st)
{
    free(st->data);
    free(st->ends);
    memset(st, 0, sizeof(*st));
}

int stream_check(const stream_t* st, size_t idx, const msgpack_object* obj)
{
    msgpack_sbuffer sb;
    msgpack_packer pk;
    size_t b = idx ? st->ends[idx - 1] : 0, e = st->ends[idx];
    int bad;
    msgpack_sbuffer_init(&sb);
    msgpack_packer_init(&pk, &sb, msgpack_sbuffer_write);
    msgpack_pack_object(&pk, *obj);
    bad = sb.size != e - b || memcmp(sb.data, st->data + b, sb.size) != 0;
    msgpack_sbuffer_destroy(&sb);
    return bad;
}
