/* Replay synthetic captures through redisReader with different chunkings and
 * report the CPU work spent per input byte.
 *
 *   bench/replay            run all scenarios
 *   bench/replay --dump F   also write the push capture to F
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#ifdef __APPLE__
#include <unistd.h>
#include <libproc.h>
#endif
#include "hiredis.h"
#include "read.h"

static const char *unit = "instr";

static uint64_t work_now(void) {
#ifdef __APPLE__
    struct rusage_info_v4 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0 && ri.ri_instructions)
        return ri.ri_instructions;
#endif
    struct timespec ts;
    unit = "cpu-ns";
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static unsigned long long seed = 1;
static unsigned rnd(void) {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(seed >> 33);
}

/* Keyspace-notification style RESP3 pushes, some carrying a large text
 * payload as a simple string (as emitted by a module we use). */
static char *capture_push(size_t *outn) {
    size_t cap = 2u << 20, n = 0;
    char *b = malloc(cap);
    for (int i = 0; i < 6; i++) {
        n += sprintf(b + n, ">4\r\n$7\r\nmessage\r\n$12\r\n__keyspace__\r\n:%d\r\n+", i);
        size_t L = 20000 + 7000 * (size_t)i;
        for (size_t j = 0; j < L; j++) b[n++] = (char)('a' + (j * 11 + (size_t)i) % 26);
        n += sprintf(b + n, "\r\n");
        n += sprintf(b + n, "%%2\r\n$4\r\nsize\r\n(");
        for (size_t j = 0; j < L / 2; j++) b[n++] = (char)('1' + (j * 3) % 9);
        n += sprintf(b + n, "\r\n$2\r\nok\r\n#t\r\n");
    }
    *outn = n;
    return b;
}

/* Pipelined replies: a mix of small bulk strings, integers and statuses. */
static char *capture_pipeline(size_t target, size_t *outn) {
    char *b = malloc(target + 256);
    size_t n = 0;
    for (unsigned k = 0; n < target; k++) {
        switch (k % 3) {
        case 0: n += sprintf(b + n, "$64\r\n"); memset(b + n, 'p', 64); n += 64; n += sprintf(b + n, "\r\n"); break;
        case 1: n += sprintf(b + n, ":%u\r\n", k); break;
        default: n += sprintf(b + n, "+QUEUED\r\n"); break;
        }
    }
    *outn = n;
    return b;
}

static unsigned long drain(redisReader *r) {
    unsigned long got = 0;
    for (;;) {
        void *rep = NULL;
        if (redisReaderGetReply(r, &rep) != REDIS_OK) {
            fprintf(stderr, "reader error: %s\n", r->errstr);
            exit(1);
        }
        if (!rep) return got;
        freeReplyObject(rep);
        got++;
    }
}

/* maxchunk == 0 means one single feed. */
static double replay(const char *b, size_t n, size_t maxchunk, unsigned long *replies) {
    redisReader *r = redisReaderCreate();
    unsigned long got = 0;
    seed = 7;
    uint64_t t0 = work_now();
    for (size_t off = 0; off < n;) {
        size_t c = maxchunk ? 1 + rnd() % maxchunk : n;
        if (c > n - off) c = n - off;
        redisReaderFeed(r, b + off, c);
        got += drain(r);
        off += c;
    }
    uint64_t t1 = work_now();
    redisReaderFree(r);
    *replies = got;
    return (double)(t1 - t0) / (double)n;
}

int main(int argc, char **argv) {
    size_t n;
    unsigned long rep;
    char *push = capture_push(&n);

    if (argc == 3 && !strcmp(argv[1], "--dump")) {
        FILE *f = fopen(argv[2], "wb");
        if (f) { fwrite(push, 1, n, f); fclose(f); }
    }

    printf("push capture: %zu bytes\n", n);
    size_t chunks[] = {0, 4096, 512, 48, 8};
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++) {
        double w = replay(push, n, chunks[i], &rep);
        if (chunks[i]) printf("  chunks of 1..%-5zu %10.1f %s/byte  replies=%lu\n", chunks[i], w, unit, rep);
        else printf("  single feed        %10.1f %s/byte  replies=%lu\n", w, unit, rep);
    }

    printf("pipelined replies, single feed:\n");
    size_t sizes[] = {256u << 10, 1u << 20, 2u << 20, 4u << 20};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        char *p = capture_pipeline(sizes[i], &n);
        double w = replay(p, n, 0, &rep);
        printf("  %7zu KiB          %10.1f %s/byte  replies=%lu\n", n >> 10, w, unit, rep);
        free(p);
    }
    free(push);
    return 0;
}
