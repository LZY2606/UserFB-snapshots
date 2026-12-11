/*--

Times the 16-bit interfaces on chat-like UTF-16 text: suffix array,
Burrows-Wheeler transform and inverse transform, grouped by message length.

Build with -DLIBSAIS_BUILD_EXAMPLES=ON, then run build/utf16_messages.

--*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "libsais16.h"

static uint64_t rng_state = 0x2545F4914F6CDD1DULL;

static uint32_t rnd(void)
{
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17;
    return (uint32_t)(rng_state >> 11);
}

static double cpu_seconds(void)
{
    struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* han: percentage of CJK characters; the rest is ASCII words, punctuation and the odd emoji */
static void make_message(uint16_t * T, int32_t n, int han)
{
    static const char * words[] = { "ok", "the", "build", "is", "green", "again", "lgtm", "see", "you", "at", "ten", "deploy", "rollback", "ping", "thanks", "log", "error", "retry" };
    int32_t i = 0;

    while (i < n)
    {
        uint32_t r = rnd() % 100;
        if ((int)r < han)
        {
            uint32_t z = rnd() % 4096; z = (z * z) >> 12; /* skewed toward common characters */
            T[i++] = (uint16_t)(0x4E00 + z * 5);
        }
        else if (r < 97)
        {
            const char * w = words[rnd() % (sizeof(words) / sizeof(words[0]))];
            while (*w && i < n) { T[i++] = (uint16_t)*w++; }
            if (i < n) { T[i++] = (uint16_t)(rnd() % 5 ? ' ' : (rnd() % 2 ? 0xFF0C : 0x3002)); }
        }
        else if (i + 1 < n)
        {
            T[i++] = 0xD83D; T[i++] = (uint16_t)(0xDE00 + rnd() % 80);
        }
        else
        {
            T[i++] = '!';
        }
    }
}

int main(void)
{
    static const int32_t bands[] = { 64, 256, 1024, 4096, 8192, 65536, 1048576 };
    static const int32_t counts[] = { 400, 400, 200, 100, 60, 8, 2 };
    int32_t b, maxn = bands[sizeof(bands) / sizeof(bands[0]) - 1];

    uint16_t * T = (uint16_t *)malloc((size_t)maxn * sizeof(uint16_t));
    uint16_t * U = (uint16_t *)malloc((size_t)maxn * sizeof(uint16_t));
    uint16_t * V = (uint16_t *)malloc((size_t)maxn * sizeof(uint16_t));
    int32_t *  A = (int32_t *)malloc(((size_t)maxn + 1) * sizeof(int32_t));
    int32_t *  F = (int32_t *)malloc(65536 * sizeof(int32_t));

    if (T == NULL || U == NULL || V == NULL || A == NULL || F == NULL) { fprintf(stderr, "out of memory\n"); return 1; }

    printf("%10s %8s %12s %12s %12s\n", "max length", "count", "sa us/call", "bwt us/call", "unbwt us/call");

    for (b = 0; b < (int32_t)(sizeof(bands) / sizeof(bands[0])); ++b)
    {
        double t_sa = 0, t_bwt = 0, t_unbwt = 0; int32_t k, bad = 0;

        for (k = 0; k < counts[b]; ++k)
        {
            int32_t n = bands[b] / 2 + (int32_t)(rnd() % (uint32_t)(bands[b] / 2)), idx;
            double t0, t1, t2, t3;

            make_message(T, n, (int)(rnd() % 90));

            t0 = cpu_seconds();
            if (libsais16(T, A, n, 0, F) != 0) { bad++; }
            t1 = cpu_seconds();
            idx = libsais16_bwt(T, U, A, n, 0, F);
            t2 = cpu_seconds();
            if (idx < 0 || libsais16_unbwt(U, V, A, n, F, idx) != 0 || memcmp(T, V, (size_t)n * sizeof(uint16_t)) != 0) { bad++; }
            t3 = cpu_seconds();

            t_sa += t1 - t0; t_bwt += t2 - t1; t_unbwt += t3 - t2;
        }

        printf("%10d %8d %12.1f %12.1f %12.1f%s\n", bands[b], counts[b],
            1e6 * t_sa / counts[b], 1e6 * t_bwt / counts[b], 1e6 * t_unbwt / counts[b], bad ? "  ROUNDTRIP FAILED" : "");
    }

    free(F); free(A); free(V); free(U); free(T);
    return 0;
}
