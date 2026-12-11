/*
 * stream_demo : compare the streaming API with the one-shot API.
 *
 * Usage :
 *   stream_demo [file]          bulk mode : hash a file (or 8 MB of generated data)
 *                               one-shot, then through the streaming API with
 *                               several chunk sizes.
 *   stream_demo -m [count]      message mode : hash many short records,
 *                               each one delivered in small pieces, with a
 *                               per-record seed (default count : 300000).
 */
#define XXH_STATIC_LINKING_ONLY
#include "xxhash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_sec(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static unsigned long long rng_state = 0x243F6A8885A308D3ULL;
static unsigned rnd(void)
{
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(rng_state >> 33);
}

static unsigned char* load(const char* path, size_t* size)
{
    unsigned char* buf;
    if (path == NULL) {
        size_t i, n = 8u << 20;
        buf = (unsigned char*)malloc(n);
        if (buf == NULL) return NULL;
        for (i = 0; i < n; i++) buf[i] = (unsigned char)(rnd() >> 7);
        *size = n;
        return buf;
    } else {
        FILE* f = fopen(path, "rb");
        long n;
        if (f == NULL) return NULL;
        fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
        buf = (unsigned char*)malloc((size_t)n + 1);
        if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); return NULL; }
        fclose(f);
        *size = (size_t)n;
        return buf;
    }
}

static XXH64_hash_t stream3(XXH3_state_t* st, const unsigned char* p, size_t n, size_t chunk)
{
    size_t off = 0;
    XXH3_64bits_reset(st);
    while (off < n) {
        size_t c = chunk ? chunk : 1 + (rnd() % 16);
        if (c > n - off) c = n - off;
        XXH3_64bits_update(st, p + off, c);
        off += c;
    }
    return XXH3_64bits_digest(st);
}

static int bulk_mode(const char* path)
{
    static const size_t chunks[] = { 0, 1, 7, 64, 100, 256, 1000, 4096, 65536 };
    size_t n, i;
    unsigned char* p = load(path, &n);
    XXH3_state_t* st = XXH3_createState();
    XXH64_hash_t ref;
    double t0, dt;
    int bad = 0;
    if (p == NULL || st == NULL) { fprintf(stderr, "cannot load input\n"); return 2; }

    t0 = now_sec(); ref = XXH3_64bits(p, n); dt = now_sec() - t0;
    printf("%-14s %016llx  %8.1f MB/s\n", "one-shot", (unsigned long long)ref, (double)n / dt / 1e6);
    for (i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++) {
        char name[32];
        XXH64_hash_t h;
        if (chunks[i]) sprintf(name, "chunk %zu", chunks[i]); else strcpy(name, "chunk 1..16");
        t0 = now_sec(); h = stream3(st, p, n, chunks[i]); dt = now_sec() - t0;
        printf("%-14s %016llx  %8.1f MB/s%s\n", name, (unsigned long long)h,
               (double)n / dt / 1e6, h == ref ? "" : "  MISMATCH");
        bad += (h != ref);
    }
    XXH3_freeState(st);
    free(p);
    return bad ? 1 : 0;
}

static int message_mode(size_t count)
{
    size_t const pool = 1u << 20;
    unsigned char* data = (unsigned char*)malloc(pool + 4096);
    unsigned short* lens = (unsigned short*)malloc(count * sizeof(*lens));
    XXH3_state_t* st = XXH3_createState();
    XXH64_hash_t sumOne = 0, sumStream = 0;
    double t0, tOne, tStream;
    size_t i;
    if (data == NULL || lens == NULL || st == NULL) return 2;
    for (i = 0; i < pool + 4096; i++) data[i] = (unsigned char)(rnd() >> 11);
    for (i = 0; i < count; i++) lens[i] = (unsigned short)(1 + rnd() % 200);

    t0 = now_sec();
    for (i = 0; i < count; i++)
        sumOne += XXH3_64bits_withSeed(data + (i * 977) % pool, lens[i], (XXH64_hash_t)i * 31 + 7);
    tOne = now_sec() - t0;

    rng_state = 99;
    t0 = now_sec();
    for (i = 0; i < count; i++) {
        const unsigned char* p = data + (i * 977) % pool;
        size_t off = 0, n = lens[i];
        XXH3_64bits_reset_withSeed(st, (XXH64_hash_t)i * 31 + 7);
        while (off < n) {
            size_t c = 1 + (rnd() % 16);
            if (c > n - off) c = n - off;
            XXH3_64bits_update(st, p + off, c);
            off += c;
        }
        sumStream += XXH3_64bits_digest(st);
    }
    tStream = now_sec() - t0;

    printf("records        %zu\n", count);
    printf("xxh3 one-shot  %6.1f ns/record\n", tOne / (double)count * 1e9);
    printf("xxh3 streamed  %6.1f ns/record  (%.2fx one-shot)%s\n", tStream / (double)count * 1e9,
           tStream / tOne, sumOne == sumStream ? "" : "  MISMATCH");
    {   XXH64_state_t* s64 = XXH64_createState();
        XXH64_hash_t one64 = 0, str64 = 0;
        double t64one, t64str;
        t0 = now_sec();
        for (i = 0; i < count; i++)
            one64 += XXH64(data + (i * 977) % pool, lens[i], (XXH64_hash_t)i * 31 + 7);
        t64one = now_sec() - t0;
        rng_state = 99;
        t0 = now_sec();
        for (i = 0; i < count; i++) {
            const unsigned char* p = data + (i * 977) % pool;
            size_t off = 0, n = lens[i];
            XXH64_reset(s64, (XXH64_hash_t)i * 31 + 7);
            while (off < n) {
                size_t c = 1 + (rnd() % 16);
                if (c > n - off) c = n - off;
                XXH64_update(s64, p + off, c);
                off += c;
            }
            str64 += XXH64_digest(s64);
        }
        t64str = now_sec() - t0;
        printf("xxh64 one-shot %6.1f ns/record\n", t64one / (double)count * 1e9);
        printf("xxh64 streamed %6.1f ns/record  (%.2fx one-shot)%s\n", t64str / (double)count * 1e9,
               t64str / t64one, one64 == str64 ? "" : "  MISMATCH");
        XXH64_freeState(s64);
    }
    XXH3_freeState(st);
    free(lens);
    free(data);
    return sumOne == sumStream ? 0 : 1;
}

int main(int argc, char** argv)
{
    if (argc >= 2 && strcmp(argv[1], "-m") == 0)
        return message_mode(argc >= 3 ? (size_t)strtoul(argv[2], NULL, 10) : 300000);
    return bulk_mode(argc >= 2 ? argv[1] : NULL);
}
