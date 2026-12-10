/*
    decbench - measure Lizard block decode throughput on a small-record
    dominated workload (with a few tens-of-KB records), across all levels.
    Reports decoded MB/s.  GPL v2, same as tests/.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "lizard_compress.h"
#include "lizard_decompress.h"

static unsigned rs = 0x9e3779b9u;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }

static void fill(unsigned char* p, int n, int pat)
{
    int i;
    if (pat == 0) { for (i = 0; i < n; i++) p[i] = (unsigned char)(rnd() >> 16); return; }
    if (pat == 1) {
        int pos = 0;
        while (pos < n) { int run = 1 + rnd() % 64; int v = rnd(); if (pos+run>n) run=n-pos; memset(p+pos,v,run); pos+=run; }
        return;
    }
    for (i = 0; i < n; i++) p[i] = (unsigned char)("the quick brown lizard jumps over lazy logs 1234567890 "[rnd() % 54]);
}

#define NBLOCKS 512
#define MAXREC  40000

int main(void)
{
    static int sizes[NBLOCKS];
    static unsigned char* src[NBLOCKS];
    static unsigned char* comp[NBLOCKS];
    static int clen[NBLOCKS];
    unsigned char* out = malloc(MAXREC);
    int lv, b, it;
    long long totalOut = 0;
    clock_t t0, t1;

    for (b = 0; b < NBLOCKS; b++) {
        sizes[b] = (b % 50 == 49) ? MAXREC : (300 + rnd() % 2700);
        src[b] = malloc(sizes[b] + 64);
        comp[b] = malloc(Lizard_compressBound(sizes[b]));
        fill(src[b], sizes[b], b % 3);
    }

    for (lv = LIZARD_MIN_CLEVEL; lv <= LIZARD_MAX_CLEVEL; lv++) {
        totalOut = 0;
        for (b = 0; b < NBLOCKS; b++) {
            clen[b] = Lizard_compress((const char*)src[b], (char*)comp[b], sizes[b],
                                      Lizard_compressBound(sizes[b]), lv);
            if (clen[b] <= 0) { printf("compress fail lv=%d b=%d\n", lv, b); return 1; }
            totalOut += sizes[b];
        }
        /* correctness */
        for (b = 0; b < NBLOCKS; b++) {
            int d = Lizard_decompress_safe((const char*)comp[b], (char*)out, clen[b], sizes[b]);
            if (d != sizes[b] || memcmp(out, src[b], sizes[b])) { printf("mismatch lv=%d b=%d d=%d\n", lv, b, d); return 1; }
        }
        t0 = clock();
        for (it = 0; it < 200; it++)
            for (b = 0; b < NBLOCKS; b++) {
                int d = Lizard_decompress_safe((const char*)comp[b], (char*)out, clen[b], sizes[b]);
                if (d != sizes[b]) { printf("fail lv=%d\n", lv); return 1; }
            }
        t1 = clock();
        {
            double secs = (double)(t1 - t0) / CLOCKS_PER_SEC;
            double mb = (double)totalOut * 200 / (1024.0 * 1024.0);
            printf("level %2d: %8.1f MB/s\n", lv, mb / secs);
        }
    }
    return 0;
}
