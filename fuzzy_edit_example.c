/*
 * fuzzy_edit_example.c — incremental editable fuzzy hashing demo.
 *
 * This is a small C99 example for the fuzzy_edit API added to libfuzzy.
 * It builds a buffer of program-generated benign binary data (including
 * zero and high bytes), creates an editable summary, performs a few
 * splices (replace / insert / delete) and prints the ssdeep digest for
 * every flag combination together with the cumulative work counters.
 *
 * Build against an installed libfuzzy:
 *
 *   cc -std=c99 -O2 -I/usr/local/include fuzzy_edit_example.c \
 *       -lfuzzy -o fuzzy_edit_example
 *
 * Or directly from a checkout (as sanity/run.sh does for the tests):
 *
 *   cc -std=c99 -D_POSIX_C_SOURCE=200809L -O2 -I. \
 *       fuzzy_edit_example.c fuzzy_edit.c fuzzy.c edit_dist.c \
 *       -o fuzzy_edit_example
 *
 * The example also cross-checks every digest against the original
 * streaming interface (fuzzy_new/fuzzy_update/fuzzy_digest) so it doubles
 * as a usage sanity check.  It uses only the C standard library and the
 * libfuzzy headers; no network or runtime downloads are involved.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "fuzzy_edit.h"
#include "fuzzy.h"

#define DEMO_SIZE (64u * 1024u)

static uint32_t lcg(uint32_t *x)
{
    *x = (*x) * 1664525u + 1013904223u;
    return *x;
}

/* Reference digest via the original streaming API, fed in small chunks. */
static void reference_digest(const unsigned char *data, size_t n,
                            unsigned int flags, char *out)
{
    struct fuzzy_state *st = fuzzy_new();
    size_t i = 0;
    if (st == NULL) {
        fprintf(stderr, "fuzzy_new failed\n");
        exit(EXIT_FAILURE);
    }
    while (i < n) {
        size_t step = (i % 37u) + 1u;
        if (step > n - i)
            step = n - i;
        if (fuzzy_update(st, data + i, step) != 0) {
            fprintf(stderr, "fuzzy_update failed\n");
            exit(EXIT_FAILURE);
        }
        i += step;
    }
    if (fuzzy_digest(st, out, flags) != 0) {
        fprintf(stderr, "fuzzy_digest failed\n");
        exit(EXIT_FAILURE);
    }
    fuzzy_free(st);
}

static void print_digests(const char *label, struct fuzzy_edit *fe,
                          const unsigned char *flat, size_t n)
{
    static const unsigned int flags[4] = {
        0u, FUZZY_FLAG_ELIMSEQ, FUZZY_FLAG_NOTRUNC,
        FUZZY_FLAG_ELIMSEQ | FUZZY_FLAG_NOTRUNC
    };
    static const char *names[4] = {
        "default", "elimseq", "notrunc", "elimseq+notrunc"
    };
    unsigned int f;
    printf("== %s (size=%zu) ==\n", label, fuzzy_edit_size(fe));
    for (f = 0; f < 4; ++f) {
        char got[FUZZY_MAX_RESULT];
        char want[FUZZY_MAX_RESULT];
        if (fuzzy_edit_digest(fe, got, flags[f]) != 0) {
            fprintf(stderr, "fuzzy_edit_digest failed for %s\n", names[f]);
            exit(EXIT_FAILURE);
        }
        reference_digest(flat, n, flags[f], want);
        printf("  %-16s %s%s\n", names[f], got,
               strcmp(got, want) == 0 ? "  [matches streaming]"
                                     : "  [MISMATCH!]");
        if (strcmp(got, want) != 0)
            exit(EXIT_FAILURE);
    }
}

int main(void)
{
    unsigned char *flat = malloc(DEMO_SIZE + 4096);
    unsigned char *insert = malloc(4096);
    struct fuzzy_edit *fe;
    uint32_t seed = 0xC0FFEEu;
    uint64_t raw_bytes, node_visits;
    size_t n = DEMO_SIZE;
    size_t i;

    if (flat == NULL || insert == NULL) {
        fprintf(stderr, "out of memory\n");
        return EXIT_FAILURE;
    }

    /* Program-generated benign binary material with zero and high bytes. */
    for (i = 0; i < DEMO_SIZE; ++i)
        flat[i] = (unsigned char)(lcg(&seed) >> 24);
    flat[1000] = 0;
    flat[1001] = 0;
    flat[DEMO_SIZE - 1] = 0xFF;

    /* Construction copies the input; flat remains ours to mutate later. */
    fe = fuzzy_edit_new(flat, n);
    if (fe == NULL) {
        fprintf(stderr, "fuzzy_edit_new failed\n");
        return EXIT_FAILURE;
    }
    print_digests("initial", fe, flat, n);

    /* 1) Replace a 256-byte window around the middle with new bytes. */
    for (i = 0; i < 256; ++i)
        insert[i] = (unsigned char)(lcg(&seed) >> 24);
    if (fuzzy_edit_splice(fe, n / 2, 256, insert, 256) != 0) {
        fprintf(stderr, "replace splice failed\n");
        return EXIT_FAILURE;
    }
    memcpy(flat + n / 2, insert, 256); /* keep the flat mirror in sync */
    print_digests("after 256-byte replace", fe, flat, n);

    /* 2) Insert 11 bytes near the front (a sub-window seam edit). */
    for (i = 0; i < 11; ++i)
        insert[i] = (unsigned char)(i * 37u + 1u);
    if (fuzzy_edit_splice(fe, 4096, 0, insert, 11) != 0) {
        fprintf(stderr, "insert splice failed\n");
        return EXIT_FAILURE;
    }
    memmove(flat + 4096 + 11, flat + 4096, n - 4096);
    memcpy(flat + 4096, insert, 11);
    n += 11;
    print_digests("after 11-byte insert at 4096", fe, flat, n);

    /* 3) Delete a 4096-byte block near the end. */
    {
        size_t off = n - 20000;
        if (fuzzy_edit_splice(fe, off, 4096, NULL, 0) != 0) {
            fprintf(stderr, "delete splice failed\n");
            return EXIT_FAILURE;
        }
        memmove(flat + off, flat + off + 4096, n - off - 4096);
        n -= 4096;
    }
    print_digests("after 4096-byte delete", fe, flat, n);

    fuzzy_edit_stats(fe, &raw_bytes, &node_visits);
    printf("cumulative work: raw_bytes=%llu node_visits=%llu "
           "(current size=%zu)\n",
           (unsigned long long)raw_bytes,
           (unsigned long long)node_visits,
           fuzzy_edit_size(fe));

    /* Repeated digest queries are cheap and do not change the summary. */
    {
        char r1[FUZZY_MAX_RESULT], r2[FUZZY_MAX_RESULT];
        uint64_t a, b, c, d;
        fuzzy_edit_digest(fe, r1, 0);
        fuzzy_edit_stats(fe, &a, &b);
        for (i = 0; i < 16; ++i)
            fuzzy_edit_digest(fe, r2, (unsigned int)(i & 3));
        fuzzy_edit_stats(fe, &c, &d);
        printf("repeated digests moved counters: %s\n",
               (a == c && b == d) ? "no (cache-only formatting)"
                                  : "YES (unexpected)");
    }

    fuzzy_edit_free(fe);
    free(flat);
    free(insert);
    printf("fuzzy_edit_example OK\n");
    return EXIT_SUCCESS;
}
