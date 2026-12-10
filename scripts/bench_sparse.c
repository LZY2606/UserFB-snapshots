/**
 *  Sparse dot-product smoke benchmark.
 *
 *  Generates pairs of sorted, unique `u16` term ids with `bf16` (and `i16`) weights,
 *  scores them with `simsimd_spdot_weights_u16` / `simsimd_spdot_counts_u16`, compares the
 *  results with a dense double-precision reference and reports the time per pair next to
 *  `simsimd_intersect_u16` on the same ids.
 *
 *  Build & run:  make bench-sparse
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <simsimd/simsimd.h>

typedef struct {
    simsimd_u16_t *a, *b;
    simsimd_bf16_t *aw, *bw;
    simsimd_i16_t *ac, *bc;
    size_t la, lb;
} pair_t;

static unsigned long long rng_state = 0x9E3779B97F4A7C15ull;
static unsigned rng(void) {
    rng_state ^= rng_state << 13, rng_state ^= rng_state >> 7, rng_state ^= rng_state << 17;
    return (unsigned)(rng_state >> 11);
}
static int cmp_u16(void const *x, void const *y) {
    return (int)*(simsimd_u16_t const *)x - (int)*(simsimd_u16_t const *)y;
}
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void make_pair(pair_t *p, size_t la, size_t lb, size_t common) {
    static simsimd_u16_t perm[65536];
    for (size_t i = 0; i < 65536; ++i) perm[i] = (simsimd_u16_t)i;
    size_t need = la + lb - common;
    for (size_t i = 0; i < need; ++i) {
        size_t j = i + rng() % (65536 - i);
        simsimd_u16_t t = perm[i];
        perm[i] = perm[j], perm[j] = t;
    }
    p->la = la, p->lb = lb;
    p->a = malloc(la * sizeof(simsimd_u16_t)), p->b = malloc(lb * sizeof(simsimd_u16_t));
    p->aw = malloc(la * sizeof(simsimd_bf16_t)), p->bw = malloc(lb * sizeof(simsimd_bf16_t));
    p->ac = malloc(la * sizeof(simsimd_i16_t)), p->bc = malloc(lb * sizeof(simsimd_i16_t));
    memcpy(p->a, perm, la * sizeof(simsimd_u16_t));
    memcpy(p->b, perm, common * sizeof(simsimd_u16_t));
    memcpy(p->b + common, perm + la, (lb - common) * sizeof(simsimd_u16_t));
    qsort(p->a, la, sizeof(simsimd_u16_t), cmp_u16);
    qsort(p->b, lb, sizeof(simsimd_u16_t), cmp_u16);
    for (size_t i = 0; i < la; ++i)
        simsimd_f32_to_bf16(0.01f + (rng() % 30000) / 10000.0f, p->aw + i), p->ac[i] = (simsimd_i16_t)(rng() % 64 + 1);
    for (size_t i = 0; i < lb; ++i)
        simsimd_f32_to_bf16(0.01f + (rng() % 30000) / 10000.0f, p->bw + i), p->bc[i] = (simsimd_i16_t)(rng() % 64 + 1);
}

static void reference(pair_t const *p, double *count, double *weights, double *counts) {
    static int slot[65536];
    for (size_t i = 0; i < 65536; ++i) slot[i] = -1;
    for (size_t i = 0; i < p->la; ++i) slot[p->a[i]] = (int)i;
    *count = *weights = *counts = 0;
    for (size_t j = 0; j < p->lb; ++j) {
        int i = slot[p->b[j]];
        if (i < 0) continue;
        *count += 1;
        *weights += (double)simsimd_bf16_to_f32(p->aw + i) * (double)simsimd_bf16_to_f32(p->bw + j);
        *counts += (double)p->ac[i] * (double)p->bc[j];
    }
}

int main(int argc, char **argv) {
    struct {
        char const *name;
        size_t la, lb, common;
    } shapes[] = {
        {"balanced 1024x1024", 1024, 1024, 128},
        {"skewed   64x8192", 64, 8192, 24},
    };
    size_t const pairs = argc > 1 ? (size_t)atoi(argv[1]) : 200;

    for (size_t s = 0; s < sizeof(shapes) / sizeof(shapes[0]); ++s) {
        pair_t *ps = calloc(pairs, sizeof(pair_t));
        for (size_t k = 0; k < pairs; ++k) make_pair(ps + k, shapes[s].la, shapes[s].lb, shapes[s].common);

        size_t bad_count = 0;
        double worst_rel = 0, worst_rel_counts = 0;
        for (size_t k = 0; k < pairs; ++k) {
            double rc, rw, rcc, got[2], gotc[2];
            reference(ps + k, &rc, &rw, &rcc);
            simsimd_spdot_weights_u16(ps[k].a, ps[k].b, ps[k].aw, ps[k].bw, ps[k].la, ps[k].lb, got);
            simsimd_spdot_counts_u16(ps[k].a, ps[k].b, ps[k].ac, ps[k].bc, ps[k].la, ps[k].lb, gotc);
            if (got[0] != rc || gotc[0] != rc) bad_count++;
            double rel = fabs(got[1] - rw) / (rw > 0 ? rw : 1);
            double relc = fabs(gotc[1] - rcc) / (rcc > 0 ? rcc : 1);
            if (rel > worst_rel) worst_rel = rel;
            if (relc > worst_rel_counts) worst_rel_counts = relc;
        }

        double sink = 0, r[2];
        double t0 = now();
        for (int rep = 0; rep < 20; ++rep)
            for (size_t k = 0; k < pairs; ++k)
                simsimd_intersect_u16(ps[k].a, ps[k].b, ps[k].la, ps[k].lb, r), sink += r[0];
        double t1 = now();
        for (int rep = 0; rep < 20; ++rep)
            for (size_t k = 0; k < pairs; ++k)
                simsimd_spdot_weights_u16(ps[k].a, ps[k].b, ps[k].aw, ps[k].bw, ps[k].la, ps[k].lb, r), sink += r[1];
        double t2 = now();

        printf("%-20s  count mismatches %zu/%zu  max rel err weights %.3g counts %.3g\n", shapes[s].name, bad_count,
               pairs, worst_rel, worst_rel_counts);
        printf("%-20s  intersect_u16 %8.1f ns/pair   spdot_weights_u16 %8.1f ns/pair   (%g)\n", "",
               (t1 - t0) / (20.0 * pairs) * 1e9, (t2 - t1) / (20.0 * pairs) * 1e9, sink > 0 ? 1.0 : 0.0);
        for (size_t k = 0; k < pairs; ++k)
            free(ps[k].a), free(ps[k].b), free(ps[k].aw), free(ps[k].bw), free(ps[k].ac), free(ps[k].bc);
        free(ps);
    }
    return 0;
}
