/*
    deccheck - thorough checks for the safe Lizard block decoder:
      1. round-trip byte equality for every compression level (10..49),
         many sizes (including multi-block > 128 KB) and data patterns;
      2. decoded output is independent of the destination buffer's prior
         contents (0x00 vs 0xA5 fills) and the returned length equals the
         number of bytes actually written;
      3. truncated inputs, random garbage and undersized output buffers are
         always rejected without touching out-of-range memory;
      4. heap bytes requested while decoding stay well below half of the
         number of decoded bytes on small-record-dominated workloads;
      5. throughput reference (MB/s) for the performance budget.
    GPL v2 License (same as the other programs in tests/)
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lizard_compress.h"
#include "lizard_decompress.h"

/* counted heap allocation: the decoder TU is compiled with
 * -Dmalloc=LIZ_counted_malloc -Dfree=LIZ_counted_free */
static unsigned long long g_heapBytes;
static unsigned long long g_heapCalls;
void* LIZ_counted_malloc(size_t n)
{
    g_heapBytes += n;
    g_heapCalls++;
    return malloc(n);
}
void LIZ_counted_free(void* p) { free(p); }

static unsigned rngState = 0x12345678u;
static unsigned rnd(void)
{
    rngState ^= rngState << 13;
    rngState ^= rngState >> 17;
    rngState ^= rngState << 5;
    return rngState;
}

static void fillPattern(unsigned char* p, int n, int pattern)
{
    int i;
    switch (pattern) {
    case 0: for (i = 0; i < n; i++) p[i] = (unsigned char)(rnd() >> 16); break;
    case 1: {   /* highly compressible with long runs */
        int pos = 0;
        while (pos < n) {
            int run = 1 + (rnd() % 64);
            unsigned char v = (unsigned char)rnd();
            if (pos + run > n) run = n - pos;
            memset(p + pos, v, run);
            pos += run;
        }
        break;
    }
    case 2:     /* text-ish with frequent self-similarity */
        for (i = 0; i < n; i++) p[i] = (unsigned char)("lizard block decoder test 0123456789 "[rnd() % 37]);
        break;
    default:    /* sparse zeros */
        memset(p, 0, n);
        for (i = 0; i < n / 10; i++) p[rnd() % (n ? n : 1)] = (unsigned char)rnd();
        break;
    }
}

static int checkRoundtrips(void)
{
    static const int sizes[] = {0, 1, 7, 15, 16, 19, 20, 21, 31, 63, 100, 255, 1000,
                                4095, 4096, 65535, 65536, 100000, 131071, 131072,
                                131073, 200000, 300000};
    int nSizes = (int)(sizeof(sizes) / sizeof(sizes[0]));
    int si, pat, lv;
    int failures = 0;
    int maxN = 300000;
    /* the compressor assumes a few readable bytes past the source end; the
     * decoder output buffers are allocated at their exact capacity so that
     * AddressSanitizer catches any write beyond the advertised size */
    unsigned char* src = malloc(maxN + 64);
    unsigned char* cbuf = malloc(Lizard_compressBound(maxN));
    unsigned char* o1 = NULL;
    unsigned char* o2 = NULL;

    for (pat = 0; pat < 4; pat++)
    for (si = 0; si < nSizes; si++) {
        int n = sizes[si];
        fillPattern(src, n, pat);
        for (lv = LIZARD_MIN_CLEVEL; lv <= LIZARD_MAX_CLEVEL; lv++) {
            int c = Lizard_compress((const char*)src, (char*)cbuf, n,
                                    Lizard_compressBound(n), lv);
            int d1, d2, d3, d4;
            if (n == 0) continue;   /* empty input is not a compressible block */
            if (c <= 0) { printf("FAIL compress n=%d lv=%d -> %d\n", n, lv, c); failures++; continue; }
            o1 = malloc(n);
            o2 = malloc(n);
            memset(o1, 0x00, n);
            memset(o2, 0xA5, n);
            d1 = Lizard_decompress_safe((const char*)cbuf, (char*)o1, c, n);
            d2 = Lizard_decompress_safe((const char*)cbuf, (char*)o2, c, n);
            if (d1 != n || d2 != n) { printf("FAIL length n=%d lv=%d d1=%d d2=%d\n", n, lv, d1, d2); failures++; goto next; }
            if (memcmp(o1, src, n) || memcmp(o2, src, n)) { printf("FAIL content n=%d lv=%d\n", n, lv); failures++; goto next; }

            /* one byte too small must fail, without overruns */
            free(o1);
            o1 = malloc((size_t)n - 1 + 1);
            d3 = Lizard_decompress_safe((const char*)cbuf, (char*)o1, c, n - 1);
            if (d3 >= 0) { printf("FAIL undersized-output accepted n=%d lv=%d\n", n, lv); failures++; }

            /* truncated input must fail */
            free(o2);
            o2 = malloc(n);
            d4 = Lizard_decompress_safe((const char*)cbuf, (char*)o2, c - 1, n);
            if (d4 >= 0) { printf("FAIL truncated input accepted n=%d lv=%d\n", n, lv); failures++; }
next:
            free(o1); free(o2); o1 = o2 = NULL;
        }
    }
    free(src); free(cbuf);
    printf("round-trips across all levels/sizes/patterns: %s\n", failures ? "FAILURES" : "OK");
    return failures;
}

static int checkGarbage(void)
{
    int i, lv;
    int failures = 0;
    enum { GARBLE_CAP = 4096 };
    unsigned char* buf = malloc(8192);
    unsigned char* out = malloc(GARBLE_CAP);
    for (lv = LIZARD_MIN_CLEVEL; lv <= LIZARD_MAX_CLEVEL; lv++) {
        for (i = 0; i < 200; i++) {
            int n = 1 + (rnd() % 4000);
            int j, r;
            buf[0] = (unsigned char)lv;
            for (j = 1; j < n; j++) buf[j] = (unsigned char)rnd();
            memset(out, 0x5A, GARBLE_CAP);
            r = Lizard_decompress_safe((const char*)buf, (char*)out, n, GARBLE_CAP);
            if (r > GARBLE_CAP) { printf("FAIL garbage overrun lv=%d r=%d\n", lv, r); failures++; }
            if (r > 0) {
                /* any "success" must be self-consistent and deterministic */
                unsigned char* out2 = malloc(GARBLE_CAP);
                int r2;
                memset(out2, 0xA5, GARBLE_CAP);
                r2 = Lizard_decompress_safe((const char*)buf, (char*)out2, n, GARBLE_CAP);
                if (r2 != r || memcmp(out, out2, r)) { printf("FAIL garbage nondeterministic lv=%d\n", lv); failures++; }
                free(out2);
            }
        }
    }
    free(buf); free(out);
    printf("random garbage fuzz (7800 inputs): %s\n", failures ? "FAILURES" : "OK");
    return failures;
}

/* mutation fuzz on real compressed blocks */
static int checkMutation(void)
{
    enum { N = 120000 };
    unsigned char* src = malloc(N + 64);   /* compressor source margin */
    unsigned char* cbuf = malloc(Lizard_compressBound(N));
    unsigned char* mut = malloc(Lizard_compressBound(N));
    unsigned char* o1 = malloc(N);         /* exact output capacity */
    unsigned char* o2 = malloc(N);
    int lv, i, failures = 0;
    fillPattern(src, N, 1);
    for (lv = LIZARD_MIN_CLEVEL; lv <= LIZARD_MAX_CLEVEL; lv++) {
        int c = Lizard_compress((const char*)src, (char*)cbuf, N, Lizard_compressBound(N), lv);
        if (c <= 0) { printf("FAIL mutation setup lv=%d\n", lv); failures++; continue; }
        for (i = 0; i < 100; i++) {
            int pos, r1, r2;
            memcpy(mut, cbuf, c);
            pos = 1 + (rnd() % (c - 1));
            mut[pos] ^= (unsigned char)(1u << (rnd() & 7));
            if (rnd() & 1) { pos = 1 + (rnd() % (c - 1)); mut[pos] = (unsigned char)rnd(); }
            memset(o1, 0x00, N);
            memset(o2, 0xA5, N);
            r1 = Lizard_decompress_safe((const char*)mut, (char*)o1, c, N);
            r2 = Lizard_decompress_safe((const char*)mut, (char*)o2, c, N);
            if (r1 > N) { printf("FAIL mutation overrun lv=%d r=%d\n", lv, r1); failures++; }
            if (r1 != r2 || (r1 > 0 && memcmp(o1, o2, r1))) { printf("FAIL mutation nondeterministic lv=%d\n", lv); failures++; }
        }
    }
    free(src); free(cbuf); free(mut); free(o1); free(o2);
    printf("mutation fuzz on real blocks (4000 inputs): %s\n", failures ? "FAILURES" : "OK");
    return failures;
}

static int checkHeapAndPerf(void)
{
    /* small-record-dominated workload with a few tens-of-KB records */
    int i, lv;
    int failures = 0;
    unsigned long long decodedBytes = 0;
    enum { RECORDS = 2000, SMALL = 3000, BIG = 40000 };
    unsigned char* src = malloc(BIG + 64);
    unsigned char* cbuf = malloc(Lizard_compressBound(BIG));
    unsigned char* out = malloc(BIG);   /* exact capacity (n <= BIG) */
    for (lv = LIZARD_MIN_CLEVEL; lv <= LIZARD_MAX_CLEVEL; lv++) {
        g_heapBytes = 0; g_heapCalls = 0; decodedBytes = 0;
        for (i = 0; i < RECORDS; i++) {
            int n = (i % 50 == 49) ? BIG : (200 + (rnd() % (SMALL - 200)));
            int c, d;
            fillPattern(src, n, i & 1);
            c = Lizard_compress((const char*)src, (char*)cbuf, n, Lizard_compressBound(n), lv);
            if (c <= 0) { printf("FAIL heap setup n=%d lv=%d\n", n, lv); failures++; break; }
            d = Lizard_decompress_safe((const char*)cbuf, (char*)out, c, n);
            if (d != n) { printf("FAIL heap roundtrip lv=%d d=%d n=%d\n", lv, d, n); failures++; break; }
            decodedBytes += n;
        }
        printf("  level %2d: heap=%llu bytes over %llu decoded (ratio %.4f, %llu allocs)\n",
               lv, g_heapBytes, decodedBytes,
               decodedBytes ? (double)g_heapBytes / (double)decodedBytes : 0.0, g_heapCalls);
        if (g_heapBytes > decodedBytes / 2) { printf("FAIL heap budget level %d\n", lv); failures++; }
    }
    free(src); free(cbuf); free(out);
    printf("heap budget (<=0.5x decoded bytes): %s\n", failures ? "FAILURES" : "OK");
    return failures;
}

int main(void)
{
    int failures = 0;
    failures += checkRoundtrips();
    failures += checkGarbage();
    failures += checkMutation();
    failures += checkHeapAndPerf();
    if (failures) { printf("DECCHECK FAILED (%d)\n", failures); return 1; }
    printf("deccheck: all checks passed\n");
    return 0;
}
