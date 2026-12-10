/* raxload: replays a keyspace-like workload against rax and reports the
 * allocator traffic of every phase.
 *
 * Usage: raxload [-n keys] [-s seed] [-m stream:text:bin:dense] [-q]
 *
 * Keys are a mix of three families, inserted interleaved:
 *   stream  16 byte big endian <ms><seq> ids, ms mostly increasing
 *   text    "t<tenant>:u<user>:<kind>:<hex token>" style names
 *   bin     random 6..12 byte binary ids
 *   dense   4 byte big endian ids drawn from a dense range
 * Phases: load, lookup, scan, range, trim, churn, free. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "../rax.h"
#include "countalloc.h"

static uint64_t rng_state;
static uint64_t rnd(void) {
    uint64_t z = (rng_state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

typedef struct { unsigned char b[40]; uint8_t len; uint8_t fam; } key_t_;

static void put_be64(unsigned char *p, uint64_t v) {
    for (int i = 7; i >= 0; i--) { p[i] = v & 0xff; v >>= 8; }
}

static const char *kinds[] = {"sess","cart","rl","lock","feed","inbox"};

static void gen_keys(key_t_ *k, size_t n, int ws, int wt, int wb, int wd) {
    uint64_t ms = 1700000000000ULL, seq = 0;
    int tot = ws + wt + wb + wd;
    uint64_t span = (uint64_t)n * 2 + 1;
    for (size_t i = 0; i < n; i++) {
        int r = (int)(rnd() % (uint64_t)tot);
        if (r < ws) {
            uint64_t step = rnd() % 8;
            if (step < 5) { seq++; } else { ms += step - 4; seq = 0; }
            put_be64(k[i].b, ms); put_be64(k[i].b + 8, seq);
            k[i].len = 16; k[i].fam = 0;
        } else if (r < ws + wt) {
            unsigned tenant = (unsigned)(rnd() % 12);
            unsigned user = (unsigned)(rnd() % 50000);
            const char *kind = kinds[rnd() % 6];
            unsigned tok = (unsigned)rnd();
            int l = snprintf((char*)k[i].b, sizeof(k[i].b), "t%u:u%u:%s:%08x",
                             tenant, user, kind, tok);
            k[i].len = (uint8_t)l; k[i].fam = 1;
        } else if (r < ws + wt + wb) {
            int l = 6 + (int)(rnd() % 7);
            uint64_t a = rnd(), b = rnd();
            memcpy(k[i].b, &a, 8); memcpy(k[i].b + 8, &b, 8);
            k[i].len = (uint8_t)l; k[i].fam = 2;
        } else {
            uint64_t id = 0x01000000ULL + rnd() % span;
            put_be64(k[i].b, id << 32);
            k[i].len = 4; k[i].fam = 3;
        }
    }
}

static double now(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int quiet;
static void report(const char *phase, size_t ops, double t0) {
    double dt = now() - t0;
    if (!quiet)
        printf("%-7s ops=%-8zu malloc=%-8llu realloc=%-8llu free=%-8llu "
               "calls/op=%.2f req_bytes=%llu live=%llu peak=%llu ms=%.1f\n",
               phase, ops,
               (unsigned long long)ca_stats.mallocs,
               (unsigned long long)ca_stats.reallocs,
               (unsigned long long)ca_stats.frees,
               ops ? (double)(ca_stats.mallocs + ca_stats.reallocs) / ops : 0.0,
               (unsigned long long)ca_stats.requested_bytes,
               (unsigned long long)ca_stats.live_bytes,
               (unsigned long long)ca_stats.phase_peak, dt * 1000);
}

static uint64_t fnv(uint64_t h, const unsigned char *p, size_t l) {
    for (size_t i = 0; i < l; i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return h ^ (l * 0x9e3779b97f4a7c15ULL);
}

int main(int argc, char **argv) {
    size_t n = 400000; uint64_t seed = 1;
    int ws = 30, wt = 30, wb = 15, wd = 25;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) n = strtoull(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) seed = strtoull(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "-m") && i + 1 < argc) {
            if (sscanf(argv[++i], "%d:%d:%d:%d", &ws, &wt, &wb, &wd) != 4 ||
                ws < 0 || wt < 0 || wb < 0 || wd < 0 || ws + wt + wb + wd == 0) return 2;
        } else if (!strcmp(argv[i], "-q")) quiet = 1;
        else { fprintf(stderr, "usage: raxload [-n keys] [-s seed] [-m s:t:b:d] [-q]\n"); return 2; }
    }
    rng_state = seed;
    key_t_ *k = malloc(sizeof(*k) * n);
    gen_keys(k, n, ws, wt, wb, wd);

    uint64_t tm = 0, tr = 0, tb = 0;
    double t0;
    rax *r = raxNew();
    size_t inserted = 0;

    ca_reset_counters(); t0 = now();
    for (size_t i = 0; i < n; i++)
        inserted += raxInsert(r, k[i].b, k[i].len, (void*)(uintptr_t)(i + 1), NULL);
    report("load", n, t0); tm += ca_stats.mallocs; tr += ca_stats.reallocs; tb += ca_stats.requested_bytes;

    ca_reset_counters(); t0 = now();
    size_t found = 0;
    for (size_t i = 0; i < n; i += 3) found += raxFind(r, k[i].b, k[i].len) != raxNotFound;
    report("lookup", n / 3, t0);

    ca_reset_counters(); t0 = now();
    raxIterator it; raxStart(&it, r); raxSeek(&it, "^", NULL, 0);
    uint64_t h = 0xcbf29ce484222325ULL; size_t scanned = 0;
    while (raxNext(&it)) { h = fnv(h, it.key, it.key_len); scanned++; }
    raxStop(&it);
    report("scan", scanned, t0);
    uint64_t hscan = h;

    ca_reset_counters(); t0 = now();
    size_t ranged = 0;
    for (size_t q = 0; q < 2000; q++) {
        key_t_ *kk = &k[rnd() % n];
        raxStart(&it, r);
        raxSeek(&it, (q & 1) ? ">=" : "<", kk->b, kk->len);
        for (int s = 0; s < 40; s++) {
            if (!((q & 1) ? raxNext(&it) : raxPrev(&it))) break;
            h = fnv(h, it.key, it.key_len); ranged++;
        }
        raxStop(&it);
    }
    report("range", ranged, t0); tm += ca_stats.mallocs; tr += ca_stats.reallocs; tb += ca_stats.requested_bytes;

    /* Trim: drop the oldest 60% of stream ids in order, plus every
     * third non-stream key. */
    ca_reset_counters(); t0 = now();
    size_t removed = 0, nstream = 0, sseen = 0;
    for (size_t i = 0; i < n; i++) nstream += k[i].fam == 0;
    for (size_t i = 0; i < n; i++) {
        if (k[i].fam == 0) {
            if (sseen++ < nstream * 6 / 10) removed += raxRemove(r, k[i].b, k[i].len, NULL);
        } else if (i % 3 == 0) {
            removed += raxRemove(r, k[i].b, k[i].len, NULL);
        }
    }
    report("trim", removed, t0); tm += ca_stats.mallocs; tr += ca_stats.reallocs; tb += ca_stats.requested_bytes;

    /* Churn: fresh keys from the same generator, half removed again. */
    ca_reset_counters(); t0 = now();
    size_t m = n / 4;
    key_t_ *k2 = malloc(sizeof(*k2) * m);
    gen_keys(k2, m, ws, wt, wb, wd);
    size_t churn = 0;
    for (size_t i = 0; i < m; i++) {
        churn += raxInsert(r, k2[i].b, k2[i].len, NULL, NULL);
        if (i % 2 == 1) churn += raxRemove(r, k2[i-1].b, k2[i-1].len, NULL);
    }
    report("churn", m + m / 2, t0); tm += ca_stats.mallocs; tr += ca_stats.reallocs; tb += ca_stats.requested_bytes;

    raxStart(&it, r); raxSeek(&it, "$", NULL, 0);
    uint64_t h2 = 0xcbf29ce484222325ULL; size_t back = 0;
    while (raxPrev(&it)) { h2 = fnv(h2, it.key, it.key_len); back++; }
    raxStop(&it);
    uint64_t numele = raxSize(r);
    size_t numnodes = r->numnodes;

    raxFree(r);
    printf("summary keys=%zu inserted=%zu found=%zu scanned=%zu ranged=%zu removed=%zu "
           "churn=%zu back=%zu final=%llu nodes=%zu scan_hash=%016llx final_hash=%016llx check=%016llx\n",
           n, inserted, found, scanned, ranged, removed, churn, back,
           (unsigned long long)numele, numnodes,
           (unsigned long long)hscan, (unsigned long long)h2, (unsigned long long)h);
    printf("allocator mallocs=%llu reallocs=%llu requested_bytes=%llu peak_bytes=%llu leaked=%llu\n",
           (unsigned long long)tm, (unsigned long long)tr, (unsigned long long)tb,
           (unsigned long long)ca_stats.peak_bytes,
           (unsigned long long)ca_stats.live_bytes);
    free(k); free(k2);
    return 0;
}
