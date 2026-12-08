/*
 * Replay an NMEA capture through minmea_stream twice: once as a single feed and
 * once cut into random pieces, the way a UART driver or a socket hands data
 * over.  Prints what each run reported and how fast it went.
 *
 *   nmea_replay [-s SEED] [-c MAXCHUNK] [-S] [-v] FILE
 *
 * This program is free software. It comes without any warranty, to the extent
 * permitted by applicable law. You can redistribute it and/or modify it under
 * the terms of the Do What The Fuck You Want To Public License, Version 2, as
 * published by Sam Hocevar. See the COPYING file for more details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "minmea_stream.h"

struct rec {
    int kind;
    uint64_t start, end;
    uint32_t hash;
};

struct log {
    struct rec *v;
    size_t n, cap;
    size_t counts[5];
};

static uint32_t fnv(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) {
        h ^= (unsigned char) *s++;
        h *= 16777619u;
    }
    return h;
}

static void on_event(void *ctx, const struct minmea_stream_event *ev)
{
    struct log *log = ctx;
    if (log->n == log->cap) {
        log->cap = log->cap ? log->cap * 2 : 1024;
        log->v = realloc(log->v, log->cap * sizeof(*log->v));
        if (!log->v) {
            perror("realloc");
            exit(2);
        }
    }
    struct rec *r = &log->v[log->n++];
    r->kind = ev->kind;
    r->start = ev->start;
    r->end = ev->end;
    r->hash = ev->sentence ? fnv(ev->sentence) : 0;
    log->counts[ev->kind]++;
}

static uint64_t rng_state;

static uint32_t rng_next(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (uint32_t) (rng_state >> 11);
}

static void run(const unsigned char *buf, size_t len, size_t maxchunk, uint64_t seed,
                bool strict, struct log *log)
{
    struct minmea_stream stream;
    log->n = 0;
    memset(log->counts, 0, sizeof(log->counts));
    minmea_stream_init(&stream, strict, on_event, log);
    if (maxchunk == 0) {
        minmea_stream_feed(&stream, buf, len);
    } else {
        rng_state = seed * 0x9E3779B97F4A7C15ull + 1;
        size_t pos = 0;
        while (pos < len) {
            size_t n = 1 + rng_next() % maxchunk;
            if (n > len - pos)
                n = len - pos;
            minmea_stream_feed(&stream, buf + pos, n);
            pos += n;
        }
    }
    minmea_stream_finish(&stream);
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static double throughput(const unsigned char *buf, size_t len, size_t maxchunk, uint64_t seed,
                         bool strict, struct log *log)
{
    double best = 0;
    for (int round = 0; round < 3; round++) {
        double t0 = now();
        int iters = 0;
        double t;
        do {
            run(buf, len, maxchunk, seed, strict, log);
            iters++;
            t = now() - t0;
        } while (t < 0.15);
        double mbs = (double) len * iters / t / 1e6;
        if (mbs > best)
            best = mbs;
    }
    return best;
}

static void print_rec(const char *label, const struct rec *r)
{
    printf("  %s: %s [%llu, %llu)\n", label, minmea_stream_kind_name(r->kind),
           (unsigned long long) r->start, (unsigned long long) r->end);
}

int main(int argc, char **argv)
{
    uint64_t seed = 1;
    size_t maxchunk = 16;
    bool strict = false, verbose = false;
    int opt;
    while ((opt = getopt(argc, argv, "s:c:Sv")) != -1) {
        switch (opt) {
            case 's': seed = strtoull(optarg, NULL, 10); break;
            case 'c': maxchunk = strtoul(optarg, NULL, 10); break;
            case 'S': strict = true; break;
            case 'v': verbose = true; break;
            default:
                fprintf(stderr, "usage: %s [-s SEED] [-c MAXCHUNK] [-S] [-v] FILE\n", argv[0]);
                return 2;
        }
    }
    if (optind != argc - 1 || maxchunk == 0) {
        fprintf(stderr, "usage: %s [-s SEED] [-c MAXCHUNK] [-S] [-v] FILE\n", argv[0]);
        return 2;
    }

    FILE *f = fopen(argv[optind], "rb");
    if (!f) {
        perror(argv[optind]);
        return 2;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *buf = malloc(size > 0 ? size : 1);
    if (!buf || fread(buf, 1, size, f) != (size_t) size) {
        fprintf(stderr, "read failed\n");
        return 2;
    }
    fclose(f);

    struct log whole = {0}, split = {0};
    double whole_mbs = throughput(buf, size, 0, seed, strict, &whole);
    double split_mbs = throughput(buf, size, maxchunk, seed, strict, &split);

    printf("input: %ld bytes\n", size);
    printf("whole       : %8.2f MB/s  sentence=%zu bad_checksum=%zu malformed=%zu truncated=%zu overlong=%zu\n",
           whole_mbs, whole.counts[0], whole.counts[1], whole.counts[2], whole.counts[3], whole.counts[4]);
    printf("chunks 1-%-3zu: %8.2f MB/s  sentence=%zu bad_checksum=%zu malformed=%zu truncated=%zu overlong=%zu\n",
           maxchunk, split_mbs, split.counts[0], split.counts[1], split.counts[2], split.counts[3], split.counts[4]);

    size_t n = whole.n < split.n ? whole.n : split.n;
    size_t i = 0;
    while (i < n && memcmp(&whole.v[i], &split.v[i], sizeof(struct rec)) == 0)
        i++;
    if (i == n && whole.n == split.n) {
        printf("events: identical (%zu)\n", whole.n);
        return 0;
    }
    printf("events: DIFFER at #%zu (whole %zu events, chunked %zu events)\n", i, whole.n, split.n);
    size_t stop = verbose ? i + 6 : i + 1;
    for (size_t k = i; k < stop; k++) {
        if (k < whole.n)
            print_rec("whole  ", &whole.v[k]);
        if (k < split.n)
            print_rec("chunked", &split.v[k]);
    }
    return 1;
}
