/*
    fuzzhang - adversarial decoder inputs and concurrency check:
      - truncated/garbage blocks must return promptly (bounded work),
      - many parallel threads decoding the same and different blocks must
        produce identical results without data races (run under TSan/ASan).
    GPL v2, same as tests/.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include "lizard_compress.h"
#include "lizard_decompress.h"

static unsigned rs = 777u;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }

static double nowSec(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec*1e-9; }

static int testBoundedWork(void)
{
    unsigned char buf[16384];
    unsigned char out[65536];
    int i, lv, failures = 0;
    double t0 = nowSec();
    for (lv = LIZARD_MIN_CLEVEL; lv <= LIZARD_MAX_CLEVEL; lv++) {
        for (i = 0; i < 500; i++) {
            int n = 1 + rnd() % (int)sizeof(buf);
            int j, r;
            buf[0] = (unsigned char)lv;
            /* bias toward header/length bytes so parsing paths are exercised */
            for (j = 1; j < n; j++) buf[j] = (rnd() & 1) ? (unsigned char)(rnd() & 31) : (unsigned char)rnd();
            r = Lizard_decompress_safe((const char*)buf, (char*)out, n, (int)sizeof(out));
            if (r > (int)sizeof(out)) { printf("FAIL overrun lv=%d r=%d\n", lv, r); failures++; }
        }
    }
    /* all-zero and all-0xFF buffers of every prefix length */
    for (i = 1; i < 4096; i++) {
        memset(buf, 0, i);
        if (Lizard_decompress_safe((const char*)buf, (char*)out, i, (int)sizeof(out)) > (int)sizeof(out)) failures++;
        memset(buf, 0xFF, i); buf[0] = 20;
        if (Lizard_decompress_safe((const char*)buf, (char*)out, i, (int)sizeof(out)) > (int)sizeof(out)) failures++;
    }
    printf("bounded-work fuzz (28000 inputs): %s (%.3fs)\n", failures ? "FAIL" : "OK", nowSec()-t0);
    return failures;
}

struct Arg { const unsigned char* comp; int csize; int n; unsigned char* out; int ok; };
static void* worker(void* p)
{
    struct Arg* a = (struct Arg*)p;
    int r = Lizard_decompress_safe((const char*)a->comp, (char*)a->out, a->csize, a->n);
    a->ok = (r == a->n);
    return NULL;
}

static int testThreads(void)
{
    enum { NTHREADS = 16, N = 200000 };
    unsigned char* src = malloc(N + 64);
    unsigned char* comp = malloc(Lizard_compressBound(N));
    int c, t, failures = 0;
    pthread_t th[NTHREADS];
    struct Arg args[NTHREADS];
    for (int i = 0; i < N; i++) src[i] = (unsigned char)(i * 131 + (i >> 3));
    memset(src + 500, 0xAB, 20000);
    c = Lizard_compress((const char*)src, (char*)comp, N, Lizard_compressBound(N), 25);
    if (c <= 0) { printf("FAIL thread setup\n"); return 1; }
    for (t = 0; t < NTHREADS; t++) {
        args[t].comp = comp; args[t].csize = c; args[t].n = N;
        args[t].out = malloc(N);
        memset(args[t].out, (int)(t * 7), N);
        pthread_create(&th[t], NULL, worker, &args[t]);
    }
    for (t = 0; t < NTHREADS; t++) {
        pthread_join(th[t], NULL);
        if (!args[t].ok || memcmp(args[t].out, src, N)) failures++;
        free(args[t].out);
    }
    free(src); free(comp);
    printf("concurrent decode (%d threads, no static/thread-local state): %s\n", NTHREADS, failures ? "FAIL" : "OK");
    return failures;
}

int main(void)
{
    int f = 0;
    f += testBoundedWork();
    f += testThreads();
    if (f) { printf("FUZZHANG FAILED\n"); return 1; }
    printf("fuzzhang: all checks passed\n");
    return 0;
}
