/* Shape-matrix benchmark for the sparse u16 weighted intersections.
 *
 *  Direct (inlinable) calls + built-in double/int64 reference checks.
 *  Compile two binaries for A/B comparison:
 *    cc -O3 -std=c11 -Iinclude              scripts/bench_shapes.c -o build/bench_shapes_new -lm
 *    cc -O3 -std=c11 -Ibuild/oldinclude/include scripts/bench_shapes.c -o build/bench_shapes_old -lm
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <simsimd/simsimd.h>

typedef struct {
    uint16_t *a, *b, *aw, *bw;
    int16_t *ac, *bc;
    size_t la, lb;
} pair_t;

static uint64_t st = 0x123456789ABCDEF0ULL;
static uint32_t rng(void) {
    uint64_t x = st;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    st = x;
    return (uint32_t)(x >> 11);
}
static double now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}
static double bfdec(uint16_t h) {
    union { uint32_t u; float f; } c; c.u = (uint32_t)h << 16;
    return (double)c.f;
}
static int cmp16(const void *x, const void *y) {
    int a = *(const uint16_t *)x, b = *(const uint16_t *)y;
    return (a > b) - (a < b);
}
static void make(pair_t *p, size_t la, size_t lb, size_t common) {
    static uint16_t perm[65536];
    for (size_t i = 0; i < 65536; ++i) perm[i] = (uint16_t)i;
    size_t need = la + lb - common;
    for (size_t i = 0; i < need; ++i) {
        size_t j = i + rng() % (65536 - i);
        uint16_t t = perm[i]; perm[i] = perm[j]; perm[j] = t;
    }
    p->la = la; p->lb = lb;
    p->a = malloc(la * 2); p->b = malloc(lb * 2);
    p->aw = malloc(la * 2); p->bw = malloc(lb * 2);
    p->ac = malloc(la * 2); p->bc = malloc(lb * 2);
    memcpy(p->a, perm, la * 2);
    memcpy(p->b, perm, common * 2);
    memcpy(p->b + common, perm + la, (lb - common) * 2);
    qsort(p->a, la, 2, cmp16); qsort(p->b, lb, 2, cmp16);
    for (size_t i = 0; i < la; ++i) {
        float f = ((int)(rng() % 20001) - 10000) / 1000.0f;
        simsimd_f32_to_bf16(f, (simsimd_bf16_t *)p->aw + i);
        p->ac[i] = (int16_t)(rng() % 64 + 1);
    }
    for (size_t i = 0; i < lb; ++i) {
        float f = ((int)(rng() % 20001) - 10000) / 1000.0f;
        simsimd_f32_to_bf16(f, (simsimd_bf16_t *)p->bw + i);
        p->bc[i] = (int16_t)(rng() % 64 + 1);
    }
}
static void free_pair(pair_t *p) {
    free(p->a); free(p->b); free(p->aw); free(p->bw); free(p->ac); free(p->bc);
}

static volatile double g_sink;

/* Returns ns/pair (min over batches) for the three entry points. */
static void bench_shape(const char *name, size_t la, size_t lb, size_t common, int P, int reps,
                        double *t_inter, double *t_w, double *t_c, double *t_ws, double *t_cs) {
    st = 0x55AA55AA55AA55AAULL ^ (uint64_t)(la * 1000003u + lb);
    pair_t *ps = calloc((size_t)P, sizeof(pair_t));
    for (int k = 0; k < P; ++k) make(ps + k, la, lb, common);

    /* Correctness on every pair vs an independent merge reference. */
    int bad = 0;
    for (int k = 0; k < P; ++k) {
        pair_t *p = ps + k;
        size_t rc = 0, i = 0, j = 0; double rw = 0, l1 = 0; long long rcc = 0;
        while (i < p->la && j < p->lb) {
            if (p->a[i] == p->b[j]) {
                double x = bfdec(p->aw[i]), y = bfdec(p->bw[j]), pr = x * y;
                rw += pr; l1 += fabs(pr);
                rcc += (long long)p->ac[i] * (long long)p->bc[j];
                rc++; i++; j++;
            } else if (p->a[i] < p->b[j]) i++; else j++;
        }
        double gw[2], gc[2], gi[2];
        simsimd_spdot_weights_u16(p->a, p->b, (simsimd_bf16_t const *)p->aw,
                                  (simsimd_bf16_t const *)p->bw, p->la, p->lb, gw);
        simsimd_spdot_counts_u16(p->a, p->b, p->ac, p->bc, p->la, p->lb, gc);
        simsimd_intersect_u16(p->a, p->b, p->la, p->lb, gi);
        double werr = fabs(gw[1] - rw), tol = 1e-4 * l1 + 1e-12;
        if (gw[0] != (double)rc || gc[0] != (double)rc || gi[0] != (double)rc || werr > tol ||
            gc[1] != (double)rcc) {
            bad++;
            if (bad <= 3)
                printf("  BAD %s k=%d rc=%zu gw0=%.0f gc0=%.0f gi0=%.0f werr=%.3g tol=%.3g gcc=%.0f rcc=%lld\n",
                       name, k, rc, gw[0], gc[0], gi[0], werr, tol, gc[1], rcc);
        }
    }
    if (bad) printf("  CORRECTNESS %s: %d/%d BAD\n", name, bad, P);

    double r[2];
    double best_i = 1e18, best_w = 1e18, best_c = 1e18, best_ws = 1e18, best_cs = 1e18;
    for (int batch = 0; batch < 9; ++batch) {
        double t0 = now();
        for (int rep = 0; rep < reps; ++rep)
            for (int k = 0; k < P; ++k) {
                simsimd_intersect_u16(ps[k].a, ps[k].b, ps[k].la, ps[k].lb, r);
                g_sink += r[0];
            }
        double dt = now() - t0;
        if (dt < best_i) best_i = dt;

        t0 = now();
        for (int rep = 0; rep < reps; ++rep)
            for (int k = 0; k < P; ++k) {
                simsimd_spdot_weights_u16(ps[k].a, ps[k].b, (simsimd_bf16_t const *)ps[k].aw,
                                         (simsimd_bf16_t const *)ps[k].bw, ps[k].la, ps[k].lb, r);
                g_sink += r[0] + r[1];
            }
        dt = now() - t0;
        if (dt < best_w) best_w = dt;

        t0 = now();
        for (int rep = 0; rep < reps; ++rep)
            for (int k = 0; k < P; ++k) {
                simsimd_spdot_counts_u16(ps[k].a, ps[k].b, ps[k].ac, ps[k].bc, ps[k].la, ps[k].lb, r);
                g_sink += r[0] + r[1];
            }
        dt = now() - t0;
        if (dt < best_c) best_c = dt;

        t0 = now();
        for (int rep = 0; rep < reps; ++rep)
            for (int k = 0; k < P; ++k) {
                simsimd_spdot_weights_u16_serial(ps[k].a, ps[k].b, (simsimd_bf16_t const *)ps[k].aw,
                                                (simsimd_bf16_t const *)ps[k].bw, ps[k].la, ps[k].lb, r);
                g_sink += r[0] + r[1];
            }
        dt = now() - t0;
        if (dt < best_ws) best_ws = dt;

        t0 = now();
        for (int rep = 0; rep < reps; ++rep)
            for (int k = 0; k < P; ++k) {
                simsimd_spdot_counts_u16_serial(ps[k].a, ps[k].b, ps[k].ac, ps[k].bc, ps[k].la, ps[k].lb, r);
                g_sink += r[0] + r[1];
            }
        dt = now() - t0;
        if (dt < best_cs) best_cs = dt;
    }
    *t_inter = best_i / ((double)reps * P) * 1e9;
    *t_w = best_w / ((double)reps * P) * 1e9;
    *t_c = best_c / ((double)reps * P) * 1e9;
    *t_ws = best_ws / ((double)reps * P) * 1e9;
    *t_cs = best_cs / ((double)reps * P) * 1e9;
    printf("SHAPE %-20s la=%5zu lb=%5zu ratio=%6.1f common=%3zu P=%4d | intersect %9.1f | neonW %9.1f | neonC %9.1f | serW %9.1f | serC %9.1f ns/pair%s\n",
           name, la, lb, (double)(la > lb ? la : lb) / (double)(la < lb ? la : lb), common, P,
           *t_inter, *t_w, *t_c, *t_ws, *t_cs, bad ? "  CORRECTNESS-FAIL" : "  ok");
    for (int k = 0; k < P; ++k) free_pair(ps + k);
    free(ps);
}

int main(void) {
    printf("BENCH_SHAPES sink=%.0f\n", (double)g_sink);
    struct S { const char *name; size_t la, lb, common; int P, reps; } shapes[] = {
        {"balanced-1024", 1024, 1024, 128, 512, 40},
        {"balanced-1200", 1200, 1200, 200, 512, 40},
        {"ratio4-512x2048", 512, 2048, 64, 512, 40},
        {"ratio40-128x5120", 128, 5120, 24, 512, 60},
        {"ratio40-200x8000", 200, 8000, 40, 512, 60},
        {"ratio40-256x10240", 256, 10240, 64, 256, 60},
        {"ratio128-64x8192", 64, 8192, 24, 512, 80},
        {"ratio256-32x8192", 32, 8192, 16, 512, 120},
        {"ratio512-16x8192", 16, 8192, 8, 512, 160},
        {"ratio256-64x16384", 64, 16384, 24, 256, 80},
        {"ratio1024-32x32768", 32, 32768, 16, 128, 120},
    };
    double dummy[5];
    for (unsigned s = 0; s < sizeof(shapes) / sizeof(shapes[0]); ++s)
        bench_shape(shapes[s].name, shapes[s].la, shapes[s].lb, shapes[s].common, shapes[s].P,
                    shapes[s].reps, &dummy[0], &dummy[1], &dummy[2], &dummy[3], &dummy[4]);
    if (g_sink == 12345.0) printf("x");
    return 0;
}
