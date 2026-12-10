/* Verification + timing harness for simsimd sparse u16 paths.
 *
 *  Build (from repo root):
 *    cc -O3 -std=c11 -Iinclude scripts/verify_sparse.c -o build/verify_sparse -lm
 *    ./build/verify_sparse [tag] [fuzz_pairs_per_shape]
 *
 *  Scratch verification tool for the sparse dot-product fixes; not part of the
 *  public library API.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <simsimd/simsimd.h>

typedef struct {
    uint16_t *a, *b;
    uint16_t *aw, *bw; /* bf16 bit patterns */
    int16_t *ac, *bc;
    size_t la, lb;
} pair_t;

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;
static uint32_t rng(void) {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return (uint32_t)(x >> 11);
}

static double now_sec(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static double bf16_decode(uint16_t h) {
    union {
        uint32_t u;
        float f;
    } c;
    c.u = (uint32_t)h << 16;
    return (double)c.f;
}

static int cmp_u16(const void *x, const void *y) {
    int a = *(const uint16_t *)x, b = *(const uint16_t *)y;
    return (a > b) - (a < b);
}

/* Build a sorted-unique pair with exactly `common` shared ids.
 * bfmode: 0 = positive bf16 in [0.01,3.01], 1 = signed in [-10,10], 2 = extreme bit patterns.
 * count_full: nonzero -> i16 weights draw the full signed 16-bit range. */
static void make_pair(pair_t *p, size_t la, size_t lb, size_t common, int bfmode, int count_full) {
    static uint16_t perm[65536];
    for (size_t i = 0; i < 65536; ++i) perm[i] = (uint16_t)i;
    size_t need = la + lb - common;
    for (size_t i = 0; i < need; ++i) {
        size_t j = i + rng() % (65536 - i);
        uint16_t t = perm[i];
        perm[i] = perm[j];
        perm[j] = t;
    }
    p->la = la;
    p->lb = lb;
    p->a = malloc(la * 2);
    p->b = malloc(lb * 2);
    p->aw = malloc(la * 2);
    p->bw = malloc(lb * 2);
    p->ac = malloc(la * 2);
    p->bc = malloc(lb * 2);
    memcpy(p->a, perm, la * 2);
    memcpy(p->b, perm, common * 2);
    memcpy(p->b + common, perm + la, (lb - common) * 2);
    qsort(p->a, la, 2, cmp_u16);
    qsort(p->b, lb, 2, cmp_u16);

    static const uint16_t extreme_pats[] = {0x0000, 0x3F80, 0xBF80, 0x4000, 0xC000,
                                            0x7F7F, 0xFF7F, 0x0001, 0x8000, 0x3D80, 0xBD80};
    for (size_t i = 0; i < la; ++i) {
        if (bfmode == 2) {
            p->aw[i] = extreme_pats[rng() % (sizeof(extreme_pats) / sizeof(extreme_pats[0]))];
        } else {
            float f = bfmode == 0 ? (0.01f + (rng() % 30000) / 10000.0f)
                                  : ((int)(rng() % 20001) - 10000) / 1000.0f;
            simsimd_f32_to_bf16(f, (simsimd_bf16_t *)p->aw + i);
        }
        p->ac[i] = count_full ? (int16_t)(rng() & 0xFFFF) : (int16_t)(rng() % 64 + 1);
    }
    for (size_t i = 0; i < lb; ++i) {
        if (bfmode == 2) {
            p->bw[i] = extreme_pats[rng() % (sizeof(extreme_pats) / sizeof(extreme_pats[0]))];
        } else {
            float f = bfmode == 0 ? (0.01f + (rng() % 30000) / 10000.0f)
                                  : ((int)(rng() % 20001) - 10000) / 1000.0f;
            simsimd_f32_to_bf16(f, (simsimd_bf16_t *)p->bw + i);
        }
        p->bc[i] = count_full ? (int16_t)(rng() & 0xFFFF) : (int16_t)(rng() % 64 + 1);
    }
}

static void free_pair(pair_t *p) {
    free(p->a); free(p->b); free(p->aw); free(p->bw); free(p->ac); free(p->bc);
}

/* Independent double / int64 reference via plain merge. */
typedef struct {
    size_t count;
    double wsum;
    double l1;
    long long csum;
} ref_t;

static ref_t reference(pair_t const *p) {
    ref_t r = {0, 0, 0, 0};
    size_t i = 0, j = 0;
    while (i < p->la && j < p->lb) {
        uint16_t ai = p->a[i], bj = p->b[j];
        if (ai == bj) {
            double x = bf16_decode(p->aw[i]);
            double y = bf16_decode(p->bw[j]);
            double prod = x * y;
            r.wsum += prod;
            r.l1 += fabs(prod);
            r.csum += (long long)(int)p->ac[i] * (long long)(int)p->bc[j];
            r.count++;
            i++; j++;
        } else if (ai < bj) {
            i++;
        } else {
            j++;
        }
    }
    return r;
}

static int g_failures = 0;
static void check_one(pair_t *p, const char *label, int verbose) {
    ref_t r = reference(p);
    double gi[2], gw[2], gc[2], gs[2], ga[2];
    simsimd_intersect_u16(p->a, p->b, p->la, p->lb, gi);
    simsimd_spdot_weights_u16(p->a, p->b, (simsimd_bf16_t const *)p->aw,
                              (simsimd_bf16_t const *)p->bw, p->la, p->lb, gw);
    simsimd_spdot_counts_u16(p->a, p->b, p->ac, p->bc, p->la, p->lb, gc);
    /* swapped argument order */
    simsimd_spdot_weights_u16(p->b, p->a, (simsimd_bf16_t const *)p->bw,
                              (simsimd_bf16_t const *)p->aw, p->lb, p->la, gs);
    simsimd_spdot_counts_u16(p->b, p->a, p->bc, p->ac, p->lb, p->la, ga);

    int ok = 1;
    if (gi[0] != (double)r.count) { ok = 0; printf("  [COUNT intersect] %s got %.0f ref %zu\n", label, gi[0], r.count); }
    if (gw[0] != (double)r.count) { ok = 0; printf("  [COUNT weights] %s got %.0f ref %zu\n", label, gw[0], r.count); }
    if (gc[0] != (double)r.count) { ok = 0; printf("  [COUNT counts] %s got %.0f ref %zu\n", label, gc[0], r.count); }
    if (gs[0] != (double)r.count || ga[0] != (double)r.count) { ok = 0; printf("  [COUNT swapped] %s\n", label); }

    double werr = fabs(gw[1] - r.wsum);
    double wtol = 1e-4 * r.l1;
    if (!(werr <= wtol + 1e-12)) {
        ok = 0;
        printf("  [BF16] %s la=%zu lb=%zu n=%zu got=%.17g ref=%.17g err=%.3g l1=%.3g ratio=%.3g\n",
               label, p->la, p->lb, r.count, gw[1], r.wsum, werr, r.l1, r.l1 ? werr / r.l1 : 0.0);
    }
    if (fabs(gs[1] - r.wsum) > wtol + 1e-12) {
        ok = 0;
        printf("  [BF16 swapped] %s got=%.17g ref=%.17g\n", label, gs[1], r.wsum);
    }
    long long cgot = (long long)gc[1];
    if (gc[1] != (double)r.csum || cgot != r.csum) {
        ok = 0;
        printf("  [I16] %s got(double)=%.17g (lld=%lld) ref=%lld\n", label, gc[1], cgot, r.csum);
    }
    long long cgots = (long long)ga[1];
    if (ga[1] != (double)r.csum || cgots != r.csum) {
        ok = 0;
        printf("  [I16 swapped] %s got=%lld ref=%lld\n", label, cgots, r.csum);
    }
    if (verbose && ok) {
        printf("  [ok] %s n=%zu w=%.6g (rel %.2e) c=%lld\n", label, r.count, gw[1],
               r.l1 ? werr / r.l1 : 0.0, r.csum);
    }
    if (!ok) g_failures++;
}

/* Crafted edge cases with explicit ids/weights. */
static void edge_cases(void) {
    uint16_t a[65536], b[65536], aw[65536], bw[65536];
    int16_t ac[65536], bc[65536];

    /* 1. both empty */
    check_one(&(pair_t){0, 0, aw, bw, ac, bc, 0, 0}, "empty-empty", 1);

    /* 2. one side empty (small and large other side) */
    check_one(&(pair_t){a, b, aw, bw, ac, bc, 0, 100}, "empty-a-100", 1);
    check_one(&(pair_t){a, b, aw, bw, ac, bc, 100, 0}, "empty-b-100", 1);
    check_one(&(pair_t){a, b, aw, bw, ac, bc, 0, 8192}, "empty-a-8192", 1);
    check_one(&(pair_t){a, b, aw, bw, ac, bc, 8192, 0}, "empty-b-8192", 1);

    /* 3. ids pinned to 0 and 65535, lengths not multiple of 8 */
    for (size_t la = 1; la <= 20; ++la) {
        for (size_t lb = 1; lb <= 20; ++lb) {
            for (size_t i = 0; i < la; ++i) {
                a[i] = (i == 0) ? 0 : (i == la - 1 ? 65535 : (uint16_t)(100 + i * 7));
                aw[i] = (uint16_t)(((i * 12345) & 0xFFFF) ^ 0x55AA);
                ac[i] = (int16_t)((i % 2) ? 32767 : -32768);
            }
            for (size_t j = 0; j < lb; ++j) {
                b[j] = (j == 0) ? 0 : (j == lb - 1 ? 65535 : (uint16_t)(100 + j * 7));
                bw[j] = (uint16_t)(((j * 54321) & 0xFFFF) ^ 0xA5A5);
                bc[j] = (int16_t)((j % 2) ? -32768 : 32767);
            }
            char label[64];
            snprintf(label, sizeof(label), "pin0-65535 la=%zu lb=%zu", la, lb);
            check_one(&(pair_t){a, b, aw, bw, ac, bc, la, lb}, label, 0);
            check_one(&(pair_t){b, a, bw, aw, bc, ac, lb, la}, label, 0);
        }
    }

    /* 4. full vocabulary both sides, full-range weights, all matching */
    for (size_t i = 0; i < 65536; ++i) {
        a[i] = b[i] = (uint16_t)i;
        ac[i] = (int16_t)(i & 0xFFFF);
        bc[i] = (int16_t)((~i) & 0xFFFF);
        float f = ((int)(i % 2001) - 1000) * 0.01f;
        simsimd_f32_to_bf16(f, &aw[i]);
        simsimd_f32_to_bf16(-f, &bw[i]);
    }
    check_one(&(pair_t){a, b, aw, bw, ac, bc, 65536, 65536}, "full-vocab-fullrange", 1);

    /* 5. single match at id 0 / 65535 with extreme i16 weights */
    a[0] = 0; b[0] = 0; ac[0] = -32768; bc[0] = -32768;
    simsimd_f32_to_bf16(1.0f, &aw[0]); simsimd_f32_to_bf16(1.0f, &bw[0]);
    check_one(&(pair_t){a, b, aw, bw, ac, bc, 1, 1}, "id0-extreme", 1);
    a[0] = 65535; b[0] = 65535; ac[0] = 32767; bc[0] = 32767;
    check_one(&(pair_t){a, b, aw, bw, ac, bc, 1, 1}, "id65535-extreme", 1);

    /* 6. every id 0..63 matches, weights at full range with sign patterns */
    for (size_t i = 0; i < 64; ++i) {
        a[i] = b[i] = (uint16_t)i;
        ac[i] = (int16_t)((i & 1) ? 32767 : -32768);
        bc[i] = (int16_t)((i & 1) ? -32768 : 32767);
        simsimd_f32_to_bf16((float)(i - 32) * 0.5f, &aw[i]);
        simsimd_f32_to_bf16((float)(32 - i) * 0.5f, &bw[i]);
    }
    check_one(&(pair_t){a, b, aw, bw, ac, bc, 64, 64}, "small-fullrange-signs", 1);
}

static void fuzz_correctness(int pairs_per_shape) {
    struct Shape { size_t la, lb, common; } shapes[] = {
        {1, 1, 1}, {1, 8192, 1}, {64, 64, 64}, {65, 63, 20}, {8, 8, 3},
        {100, 100, 50}, {1024, 1024, 128}, {1200, 1200, 200},
        {200, 8000, 40}, {128, 5120, 24}, {64, 8192, 24},
        {32, 8192, 16}, {16, 8192, 8}, {64, 16384, 24},
        {128, 32768, 24}, {256, 4096, 40}, {7, 7000, 3},
        {33, 33, 11}, {17, 10000, 5},
    };
    for (unsigned s = 0; s < sizeof(shapes) / sizeof(shapes[0]); ++s) {
        for (int k = 0; k < pairs_per_shape; ++k) {
            rng_state = 0x9E3779B97F4A7C15ULL + (uint64_t)(s * 1000003u + k * 97u);
            pair_t p;
            int bfmode = k % 3; /* 0 positive, 1 signed, 2 extreme bits */
            int count_full = (k % 4 == 3);
            size_t common = shapes[s].common < shapes[s].la ? shapes[s].common : shapes[s].la;
            make_pair(&p, shapes[s].la, shapes[s].lb, common, bfmode, count_full);
            char label[96];
            snprintf(label, sizeof(label), "fuzz s%u k%d", s, k);
            check_one(&p, label, 0);
            free_pair(&p);
        }
    }
}

typedef void (*fn_weights_t)(simsimd_u16_t const *, simsimd_u16_t const *, simsimd_bf16_t const *,
                             simsimd_bf16_t const *, simsimd_size_t, simsimd_size_t, simsimd_distance_t *);
typedef void (*fn_counts_t)(simsimd_u16_t const *, simsimd_u16_t const *, simsimd_i16_t const *,
                           simsimd_i16_t const *, simsimd_size_t, simsimd_size_t, simsimd_distance_t *);
typedef void (*fn_intersect_t)(simsimd_u16_t const *, simsimd_u16_t const *, simsimd_size_t,
                               simsimd_size_t, simsimd_distance_t *);

static double time_weights(pair_t *ps, int P, int reps, fn_weights_t fn, double *sink) {
    double r[2];
    for (int w = 0; w < 3; ++w)
        for (int k = 0; k < P; ++k)
            fn(ps[k].a, ps[k].b, ps[k].aw, ps[k].bw, ps[k].la, ps[k].lb, r), *sink += r[1] + r[0];
    double best = 1e9;
    for (int t = 0; t < 5; ++t) {
        double t0 = now_sec();
        for (int rep = 0; rep < reps; ++rep)
            for (int k = 0; k < P; ++k)
                fn(ps[k].a, ps[k].b, ps[k].aw, ps[k].bw, ps[k].la, ps[k].lb, r),
                *sink += r[1] + r[0];
        double dt = now_sec() - t0;
        if (dt < best) best = dt;
    }
    return best / ((double)reps * P) * 1e9;
}

static double time_counts(pair_t *ps, int P, int reps, fn_counts_t fn, double *sink) {
    double r[2];
    for (int w = 0; w < 3; ++w)
        for (int k = 0; k < P; ++k)
            fn(ps[k].a, ps[k].b, ps[k].ac, ps[k].bc, ps[k].la, ps[k].lb, r), *sink += r[1] + r[0];
    double best = 1e9;
    for (int t = 0; t < 5; ++t) {
        double t0 = now_sec();
        for (int rep = 0; rep < reps; ++rep)
            for (int k = 0; k < P; ++k)
                fn(ps[k].a, ps[k].b, ps[k].ac, ps[k].bc, ps[k].la, ps[k].lb, r),
                *sink += r[1] + r[0];
        double dt = now_sec() - t0;
        if (dt < best) best = dt;
    }
    return best / ((double)reps * P) * 1e9;
}

static double time_intersect(pair_t *ps, int P, int reps, fn_intersect_t fn, double *sink) {
    double r[2];
    for (int w = 0; w < 3; ++w)
        for (int k = 0; k < P; ++k) fn(ps[k].a, ps[k].b, ps[k].la, ps[k].lb, r), *sink += r[0];
    double best = 1e9;
    for (int t = 0; t < 5; ++t) {
        double t0 = now_sec();
        for (int rep = 0; rep < reps; ++rep)
            for (int k = 0; k < P; ++k) fn(ps[k].a, ps[k].b, ps[k].la, ps[k].lb, r), *sink += r[0];
        double dt = now_sec() - t0;
        if (dt < best) best = dt;
    }
    return best / ((double)reps * P) * 1e9;
}

static int cmp_double(const void *x, const void *y) {
    double a = *(const double *)x, b = *(const double *)y;
    return (a > b) - (a < b);
}

/* Single-pair latency: median over `iters` independent calls on one pair. */
static double latency_weights(pair_t *p, int iters, fn_weights_t fn, double *sink) {
    double *samples = malloc((size_t)iters * sizeof(double));
    double r[2];
    for (int w = 0; w < 200; ++w) fn(p->a, p->b, p->aw, p->bw, p->la, p->lb, r), *sink += r[1];
    for (int it = 0; it < iters; ++it) {
        double t0 = now_sec();
        fn(p->a, p->b, p->aw, p->bw, p->la, p->lb, r);
        samples[it] = (now_sec() - t0) * 1e9;
        *sink += r[1];
    }
    qsort(samples, (size_t)iters, sizeof(double), cmp_double);
    double med = samples[iters / 2];
    free(samples);
    return med;
}

static void timing_matrix(const char *tag) {
    struct Shape { const char *name; size_t la, lb, common; int P; int reps; } shapes[] = {
        {"balanced 1024x1024", 1024, 1024, 128, 256, 40},
        {"balanced 1200x1200", 1200, 1200, 200, 256, 40},
        {"ratio4   512x2048", 512, 2048, 64, 256, 40},
        {"ratio40  200x8000", 200, 8000, 40, 256, 40},
        {"ratio40  128x5120", 128, 5120, 24, 256, 40},
        {"ratio128 64x8192", 64, 8192, 24, 256, 60},
        {"ratio256 32x8192", 32, 8192, 16, 256, 80},
        {"ratio512 16x8192", 16, 8192, 8, 256, 100},
        {"ratio256 64x16384", 64, 16384, 24, 128, 60},
        {"ratio1024 32x32768", 32, 32768, 16, 64, 30},
    };
    double sink = 0;
    printf("TIMING tag=%s (ns/pair batch-min5)\n", tag);
    for (unsigned s = 0; s < sizeof(shapes) / sizeof(shapes[0]); ++s) {
        rng_state = 0x123456789ABCDEF0ULL + s * 7919;
        pair_t *ps = calloc(shapes[s].P, sizeof(pair_t));
        for (int k = 0; k < shapes[s].P; ++k)
            make_pair(ps + k, shapes[s].la, shapes[s].lb, shapes[s].common, 1, 0);
        printf("  shape %u %s ...\n", s, shapes[s].name);
        double ti = time_intersect(ps, shapes[s].P, shapes[s].reps, simsimd_intersect_u16, &sink);
        printf("    intersect done %.1f\n", ti);
        double tw = time_weights(ps, shapes[s].P, shapes[s].reps, simsimd_spdot_weights_u16, &sink);
        printf("    weights public done %.1f\n", tw);
        double tc = time_counts(ps, shapes[s].P, shapes[s].reps, simsimd_spdot_counts_u16, &sink);
        printf("    counts public done %.1f\n", tc);
        double tws = time_weights(ps, shapes[s].P, shapes[s].reps, simsimd_spdot_weights_u16_serial, &sink);
        printf("    weights serial done %.1f\n", tws);
        double tcs = time_counts(ps, shapes[s].P, shapes[s].reps, simsimd_spdot_counts_u16_serial, &sink);
        printf("    counts serial done %.1f\n", tcs);
        printf("%-22s la=%5zu lb=%5zu | intersect %9.1f | weights %9.1f (serial %9.1f) | counts %9.1f (serial %9.1f)\n",
               shapes[s].name, shapes[s].la, shapes[s].lb, ti, tw, tws, tc, tcs);
        for (int k = 0; k < shapes[s].P; ++k) free_pair(ps + k);
        free(ps);
    }

    /* Single-pair median latency for the headline skewed shape and balanced one. */
    struct Lat { const char *name; size_t la, lb, common; } lats[] = {
        {"lat balanced 1024", 1024, 1024, 128},
        {"lat ratio40 200x8000", 200, 8000, 40},
        {"lat ratio128 64x8192", 64, 8192, 24},
        {"lat ratio256 32x8192", 32, 8192, 16},
    };
    for (unsigned s = 0; s < sizeof(lats) / sizeof(lats[0]); ++s) {
        rng_state = 0xDEADBEEFCAFEULL + s * 131;
        pair_t p;
        make_pair(&p, lats[s].la, lats[s].lb, lats[s].common, 1, 0);
        double lw = latency_weights(&p, 3000, simsimd_spdot_weights_u16, &sink);
        double lws = latency_weights(&p, 3000, simsimd_spdot_weights_u16_serial, &sink);
        printf("%-22s median single-call weights %9.1f ns (serial %9.1f ns)\n", lats[s].name, lw, lws);
        free_pair(&p);
    }
    if (sink == 123456789.0) printf("sink\n");
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *tag = argc > 1 ? argv[1] : "run";
    int do_fuzz = argc > 2 ? atoi(argv[2]) : 20;
    edge_cases();
    fuzz_correctness(do_fuzz);
    printf("CORRECTNESS failures=%d\n", g_failures);
    timing_matrix(tag);
    return g_failures ? 1 : 0;
}
