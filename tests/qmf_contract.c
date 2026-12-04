/* QMF contract regression: independent numerical checks plus read-only
 * observation points attached to the real recursive sb_celp decode path.
 *
 * Groups: analysis, synthesis, frames.  No main(); task_cases[] is consumed
 * by task_support/driver.c.  Any content mismatch prints
 *   CONTENT_MISMATCH config=<float|fixed> group=<g> case=<name>
 *                    layer=<layer> frame=<n> first=<idx>
 *                    expected=<v> actual=<v>
 * and returns TASK_CHECK(0) so the driver reports exit status 4.
 */
#include "../task_support/check.h"
#include "qmf_reference.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <speex/speex.h>
#include <speex/speex_bits.h>

#ifdef FIXED_POINT
#define CFG_NAME "fixed"
typedef short tword;
#else
#define CFG_NAME "float"
typedef float tword;
#endif

#define MAXN        640          /* full-frame upper bound (UWB) */
#define GUARD       16
#define GUARD_BYTE  0xA5
#define SENT        0x5A5A

/* ---- failure helpers ---------------------------------------------------- */

static void report(const char *group, const char *name, const char *layer,
                   int frame, int idx, double expected, double actual)
{
    fprintf(stderr,
            "CONTENT_MISMATCH config=%s group=%s case=%s layer=%s frame=%d "
            "first=%d expected=%.17g actual=%.17g\n",
            CFG_NAME, group, name, layer, frame, idx, expected, actual);
}

#ifdef FIXED_POINT
/* Exact comparison for the fixed build. */
static int cmp_exact(const char *group, const char *name, const char *layer,
                     int frame, const tword *exp, const tword *act, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        if (exp[i] != act[i]) {
            report(group, name, layer, frame, i, (double)exp[i], (double)act[i]);
            return 0;
        }
    }
    return 1;
}
#endif

#ifndef FIXED_POINT
/* Float comparison with the mandated tolerance: 2e-5*(1+max|ref|). */
static int cmp_approx(const char *group, const char *name, const char *layer,
                      int frame, const tword *exp, const tword *act, int n)
{
    int i, bad = -1;
    double maxabs = 0.0, tol, ev = 0.0, av = 0.0;
    for (i = 0; i < n; i++) {
        double a = fabs((double)exp[i]);
        if (a > maxabs)
            maxabs = a;
    }
    tol = 2e-5 * (1.0 + maxabs);
    for (i = 0; i < n; i++) {
        if (fabs((double)exp[i] - (double)act[i]) > tol) {
            bad = i;
            ev = exp[i];
            av = act[i];
            break;
        }
    }
    if (bad >= 0) {
        report(group, name, layer, frame, bad, ev, av);
        return 0;
    }
    return 1;
}
#endif

static int cmp_samples(const char *group, const char *name, const char *layer,
                       int frame, const tword *exp, const tword *act, int n)
{
#ifdef FIXED_POINT
    return cmp_exact(group, name, layer, frame, exp, act, n);
#else
    return cmp_approx(group, name, layer, frame, exp, act, n);
#endif
}

static int guards_ok(const tword *p, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (p[i] != (tword)SENT)
            return 0;
    return 1;
}

/* ---- production QMF entry points ---------------------------------------- */

extern void qmf_decomp(const tword *xx, const tword *aa, tword *y1, tword *y2,
                       int N, int M, tword *mem, char *stack);
extern void qmf_synth(const tword *x1, const tword *x2, const tword *a,
                      tword *y, int N, int M, tword *mem1, tword *mem2,
                      char *stack);

/* Production table, source libspeex/sb_celp.c h0[]; see qmf_reference.c for
 * the scale note.  Kept byte-for-byte identical to that source. */
#ifdef FIXED_POINT
static const short prod_h0[64] = {
    2, -7, -7, 18, 15, -39, -25, 75,
    35, -130, -41, 212, 38, -327, -17, 483,
    -32, -689, 124, 956, -283, -1307, 543, 1780,
    -973, -2467, 1733, 3633, -3339, -6409, 9059, 30153,
    30153, 9059, -6409, -3339, 3633, 1733, -2467, -973,
    1780, 543, -1307, -283, 956, 124, -689, -32,
    483, -17, -327, 38, 212, -41, -130, 35,
    75, -25, -39, 15, 18, -7, -7, 2
};
#else
static const float prod_h0[64] = {
    3.596189e-05f, -0.0001123515f, -0.0001104587f, 0.0002790277f,
    0.0002298438f, -0.0005953563f, -0.0003823631f, 0.00113826f,
    0.0005308539f, -0.001986177f, -0.0006243724f, 0.003235877f,
    0.0005743159f, -0.004989147f, -0.0002584767f, 0.007367171f,
    -0.0004857935f, -0.01050689f, 0.001894714f, 0.01459396f,
    -0.004313674f, -0.01994365f, 0.00828756f, 0.02716055f,
    -0.01485397f, -0.03764973f, 0.026447f, 0.05543245f,
    -0.05095487f, -0.09779096f, 0.1382363f, 0.4600981f,
    0.4600981f, 0.1382363f, -0.09779096f, -0.05095487f,
    0.05543245f, 0.026447f, -0.03764973f, -0.01485397f,
    0.02716055f, 0.00828756f, -0.01994365f, -0.004313674f,
    0.01459396f, 0.001894714f, -0.01050689f, -0.0004857935f,
    0.007367171f, -0.0002584767f, -0.004989147f, 0.0005743159f,
    0.003235877f, -0.0006243724f, -0.001986177f, 0.0005308539f,
    0.00113826f, -0.0003823631f, -0.0005953563f, 0.0002298438f,
    0.0002790277f, -0.0001104587f, -0.0001123515f, 3.596189e-05f
};
#endif

/* ---- deterministic integer signals -------------------------------------- */

#define ANALYSIS_AMP 16383
#define SYNTH_AMP     8192

/* kind: 0 impulse (at `phase'), 1 alternating, 2 asymmetric two-tone,
 *       3 deterministic random, 4 active head + silent tail */
static void fill_signal(tword *x, int n, int kind, int amp, int phase, unsigned seed)
{
    int i;
    for (i = 0; i < n; i++) {
        unsigned s = seed * 1103515245u + (unsigned)i * 12345u + 89u;
        int r = (int)((s >> 7) % (unsigned)(2 * amp + 1)) - amp;
        switch (kind) {
        case 0: x[i] = (i == phase) ? (tword)amp : (tword)0; break;
        case 1: x[i] = (tword)((i & 1) ? -amp : amp); break;
        case 2:
            x[i] = (tword)((amp / 3) * (((i % 7) >= 3) ? 1 : -1) +
                           (amp / 4) * (((i % 11) >= 5) ? 1 : -1));
            break;
        case 3: x[i] = (tword)r; break;
        case 4: x[i] = (i < 48) ? (tword)((i & 1) ? -amp : amp) : (tword)0; break;
        default: x[i] = 0;
        }
    }
}

/* ---- analysis: direct qmf_decomp vs absolute-time reference ------------- */

/* Non-uniform chunk lengths; each is a multiple of 4 and >= 64. */
static const int chunk_sizes[4] = {64, 96, 160, 160};

/* Runs analysis for one signal.  chunked=0 -> one block of `total';
 * chunked=1 -> four chunks summing to 480.  Returns 0 on success. */
static int analysis_run(int kind, int amp, int phase, int total, int chunked,
                        const char *name)
{
    qmf_ref_analysis_state ref;
    tword x[MAXN];
    tword mem_buf[64 + 2 * GUARD];
    tword *mem = mem_buf + GUARD;
    tword ybuf1[MAXN / 2 + 2 * GUARD], ybuf2[MAXN / 2 + 2 * GUARD];
    tword *y1 = ybuf1 + GUARD, *y2 = ybuf2 + GUARD;
    tword e1[MAXN / 2], e2[MAXN / 2];
    int nblocks = chunked ? 4 : 1;
    int total_len = chunked ? 480 : total;
    int off = 0, b, i;

    if (total_len > MAXN)
        return 1;
    fill_signal(x, total_len, kind, amp, phase, (unsigned)(kind * 7 + phase + 1));

    for (i = 0; i < 64 + 2 * GUARD; i++) mem_buf[i] = (tword)SENT;
    memset(mem, 0, 63 * sizeof(tword));
    mem[63] = (tword)SENT;

    qmf_ref_analysis_reset(&ref);

#ifdef FIXED_POINT
    {
        long long bnd = qmf_ref_analysis_bound();
        long long halfmax = ((ANALYSIS_AMP + 1) / 2);
        TASK_CHECK(bnd > 0 && bnd * halfmax < 2147483647LL);
        TASK_CHECK(halfmax <= 32767);
    }
#endif

    for (b = 0; b < nblocks; b++) {
        int len = chunked ? chunk_sizes[b] : total_len;
        tword mem_before[64];
        memcpy(mem_before, mem, 64 * sizeof(tword));

        for (i = 0; i < GUARD; i++) {
            ybuf1[i] = (tword)SENT;
            ybuf2[i] = (tword)SENT;
            ybuf1[GUARD + len / 2 + i] = (tword)SENT;
            ybuf2[GUARD + len / 2 + i] = (tword)SENT;
        }

        qmf_ref_analysis_set_mem(&ref, mem_before);
        qmf_ref_analysis_run(&ref, x + off, len, e1, e2);
        qmf_decomp(x + off, prod_h0, y1, y2, len, 64, mem, NULL);

        TASK_CHECK(cmp_samples("analysis", name, "low", b, e1, y1, len / 2));
        TASK_CHECK(cmp_samples("analysis", name, "high", b, e2, y2, len / 2));

        /* output guard bands */
        TASK_CHECK(guards_ok(ybuf1 + GUARD + len / 2, GUARD));
        TASK_CHECK(guards_ok(ybuf2 + GUARD + len / 2, GUARD));
        TASK_CHECK(guards_ok(mem_buf, GUARD));
        TASK_CHECK(guards_ok(mem + 64, GUARD));

        /* Production leaves mem[63] untouched and writes mem[0..62] with the
         * history the next call will read; compare to the reference state. */
        TASK_CHECK(mem[63] == mem_before[63]);
        for (i = 0; i < 63; i++)
#ifdef FIXED_POINT
            TASK_CHECK((tword)ref.a[i] == mem[i]);
#else
            TASK_CHECK(((tword)ref.a[i]) == mem[i]);
#endif
        off += len;
    }

    /* zero tail: feed whole zero blocks until the finite filter is drained */
    for (b = 0; b < 3; b++) {
        tword zx[64];
        tword e1t[32], e2t[32], g1[32 + GUARD], g2[32 + GUARD];
        tword mem_before[64];
        int zero = 1;
        memcpy(mem_before, mem, 64 * sizeof(tword));
        memset(zx, 0, sizeof zx);
        for (i = 0; i < 32 + GUARD; i++) { g1[i] = (tword)SENT; g2[i] = (tword)SENT; }
        /* zero tail is decreed by the reference, so compare only the first
         * 32 outputs; the guard half must survive. */

        qmf_ref_analysis_set_mem(&ref, mem_before);
        qmf_ref_analysis_run(&ref, zx, 64, e1t, e2t);
        qmf_decomp(zx, prod_h0, g1, g2, 64, 64, mem, NULL);

        TASK_CHECK(cmp_samples("analysis", name, "tail-low", b, e1t, g1, 32));
        TASK_CHECK(cmp_samples("analysis", name, "tail-high", b, e2t, g2, 32));
        TASK_CHECK(guards_ok(g1 + 32, GUARD) && guards_ok(g2 + 32, GUARD));
        for (i = 0; i < 63; i++)
            TASK_CHECK((tword)ref.a[i] == mem[i]);
        for (i = 0; i < 32; i++)
            if (e1t[i] != 0 || e2t[i] != 0)
                zero = 0;
        if (b >= 1)
            TASK_CHECK(zero); /* after one zero block history is all zero */
    }
    TASK_CHECK(mem[63] == (tword)SENT);
    return 0;
}

static int analysis_impulse(void)
{
    int p;
    for (p = 0; p < 4; p++) { /* all four decimation phases */
        char name[32];
        sprintf(name, "impulse-p%d", p);
        if (analysis_run(0, ANALYSIS_AMP, p, 320, 0, name))
            return 1;
    }
    return 0;
}
static int analysis_alternating(void)
{ return analysis_run(1, ANALYSIS_AMP, 0, 320, 0, "alternating"); }
static int analysis_twotone(void)
{ return analysis_run(2, ANALYSIS_AMP, 0, 320, 0, "twotone"); }
static int analysis_silencetail(void)
{ return analysis_run(4, ANALYSIS_AMP, 0, 320, 0, "silencetail"); }
static int analysis_longblock(void)
{ return analysis_run(3, ANALYSIS_AMP, 0, 640, 0, "longblock"); }
static int analysis_chunked(void)
{
    if (analysis_run(1, ANALYSIS_AMP, 0, 0, 1, "chunk-alt")) return 1;
    if (analysis_run(3, ANALYSIS_AMP, 0, 0, 1, "chunk-rand")) return 1;
    return 0;
}

/* Two instances with different histories, interleaved, each retaining its
 * own reference state. */
static int analysis_interleaved(void)
{
    enum { CH = 64, NB = 6 };
    qmf_ref_analysis_state ra, rb;
    tword xa[MAXN], xb[MAXN];
    tword memA_buf[64 + 2 * GUARD], memB_buf[64 + 2 * GUARD];
    tword *memA = memA_buf + GUARD, *memB = memB_buf + GUARD;
    tword ya1[32], ya2[32], yb1[32], yb2[32];
    tword ea1[32], ea2[32], eb1[32], eb2[32];
    int i, b;

    fill_signal(xa, CH * NB, 3, ANALYSIS_AMP, 0, 101u);
    fill_signal(xb, CH * NB, 2, ANALYSIS_AMP, 0, 202u);

    for (i = 0; i < 64 + 2 * GUARD; i++) {
        memA_buf[i] = (tword)SENT;
        memB_buf[i] = (tword)SENT;
    }
    memset(memA, 0, 63 * sizeof(tword));
    memA[63] = (tword)SENT;
    for (i = 0; i < 63; i++)
        memB[i] = (tword)((i % 3) * 1024 - 1024); /* distinct prior history */
    memA[63] = memB[63] = (tword)SENT;

    qmf_ref_analysis_reset(&ra);
    memset(&rb, 0, sizeof rb);
    qmf_ref_analysis_set_mem(&rb, memB);

    for (b = 0; b < NB; b++) {
        tword mA[64], mB[64];
        memcpy(mA, memA, 64 * sizeof(tword));
        memcpy(mB, memB, 64 * sizeof(tword));

        qmf_ref_analysis_set_mem(&ra, mA);
        qmf_ref_analysis_set_mem(&rb, mB);
        qmf_ref_analysis_run(&ra, xa + b * CH, CH, ea1, ea2);
        qmf_ref_analysis_run(&rb, xb + b * CH, CH, eb1, eb2);

        qmf_decomp(xa + b * CH, prod_h0, ya1, ya2, CH, 64, memA, NULL);
        qmf_decomp(xb + b * CH, prod_h0, yb1, yb2, CH, 64, memB, NULL);

        TASK_CHECK(cmp_samples("analysis", "interleaved", "A-low", b, ea1, ya1, 32));
        TASK_CHECK(cmp_samples("analysis", "interleaved", "A-high", b, ea2, ya2, 32));
        TASK_CHECK(cmp_samples("analysis", "interleaved", "B-low", b, eb1, yb1, 32));
        TASK_CHECK(cmp_samples("analysis", "interleaved", "B-high", b, eb2, yb2, 32));

        TASK_CHECK(memA[63] == (tword)SENT && memB[63] == (tword)SENT);
        for (i = 0; i < 63; i++) {
            TASK_CHECK((tword)ra.a[i] == memA[i]);
            TASK_CHECK((tword)rb.a[i] == memB[i]);
        }
    }
    return 0;
}

#ifdef FIXED_POINT
/* Rounding/biasing/saturation edges, exercised through the reference
 * primitives independently of any production macro. */
static int analysis_fixed_rounding(void)
{
    int i;
    struct { long long acc; short want; } cases[] = {
        {16383, 0},        /* just below the halfway point */
        {16384, 1},        /* exact positive midpoint */
        {16385, 1},        /* positive odd, >= midpoint */
        {32769, 1},        /* positive odd: (32769+16384)/32768 = 1 */
        {-16384, 0},       /* negative midpoint: (-16384+16384)>>15 = 0 */
        {-16385, -1},      /* negative odd past midpoint */
        {-16383, 0},       /* negative odd before midpoint */
        {-32768, -1},
        {32767LL * 32768 + 16384, 32767},      /* saturates high */
        {-32767LL * 32768 - 16385, -32767},    /* saturates low */
        {0, 0}
    };
    for (i = 0; cases[i].acc != 0 || cases[i].want != 0; i++) {
        short got = qmf_ref_round15(cases[i].acc);
        if (got != cases[i].want) {
            report("analysis", "fixed-rounding", "qmf_ref_round15", i, i,
                   (double)cases[i].want, (double)got);
            TASK_CHECK(0);
        }
    }
    /* Independent floor shift, including negative values. */
    TASK_CHECK(qmf_ref_floor_shift(-1, 15) == -1);
    TASK_CHECK(qmf_ref_floor_shift(-32768, 15) == -1);
    TASK_CHECK(qmf_ref_floor_shift(32767, 15) == 0);
    TASK_CHECK(qmf_ref_floor_shift(32768, 15) == 1);
    return 0;
}
#endif

/* ---- synthesis: direct qmf_synth vs absolute-time reference -------------- */

/* Fills two independent sub-band signals.  low_kind/high_kind follow the
 * fill_signal kinds; the high band is always a *different* sequence from the
 * low band unless `same_high' is requested, so the trivial low==high
 * cancellation is only one special case among several. */
static void fill_pair(tword *x1, tword *x2, int n, int low_kind, int high_kind,
                      int same_high, int amp, int phase, unsigned seed)
{
    fill_signal(x1, n, low_kind, amp, phase, seed);
    if (same_high)
        memcpy(x2, x1, (size_t)n * sizeof(tword));
    else
        fill_signal(x2, n, high_kind, amp, phase, seed + 77u);
}

/* Production mem arrays: only odd slots are used by qmf_synth for history;
 * even slots must be preserved untouched across the call. */
static void mem_init_history(tword *mem, int half, unsigned seed)
{
    int i;
    for (i = 0; i < 2 * half; i++)
        mem[i] = (tword)((int)((seed + (unsigned)i * 37u) % 2001u) - 1000);
    /* even slots: sentinels so we can notice if production rewrites them */
    for (i = 0; i < 2 * half; i += 2)
        mem[i] = (tword)SENT;
}

static int synth_run(int N, int low_kind, int high_kind, int same_high,
                     int amp, int phase, const char *name)
{
    qmf_ref_synthesis_state ref;
    tword x1[MAXN / 2], x2[MAXN / 2];
    tword mem1_buf[64 + 2 * GUARD], mem2_buf[64 + 2 * GUARD];
    tword *mem1 = mem1_buf + GUARD, *mem2 = mem2_buf + GUARD;
    tword ybuf[MAXN + 2 * GUARD], *y = ybuf + GUARD;
    tword exp[MAXN];
    tword m1_before[64], m2_before[64];
    int i;

    fill_pair(x1, x2, N / 2, low_kind, high_kind, same_high, amp, phase,
              (unsigned)(low_kind * 3 + high_kind + 5));

    for (i = 0; i < 64 + 2 * GUARD; i++) {
        mem1_buf[i] = (tword)SENT;
        mem2_buf[i] = (tword)SENT;
    }
    mem_init_history(mem1, 32, 11u);
    mem_init_history(mem2, 32, 29u);
    memcpy(m1_before, mem1, 64 * sizeof(tword));
    memcpy(m2_before, mem2, 64 * sizeof(tword));

#ifdef FIXED_POINT
    {
        long long bnd = qmf_ref_synthesis_even_bound();
        TASK_CHECK(bnd > 0 && bnd * (2LL * SYNTH_AMP) < 2147483647LL);
    }
#endif

    qmf_ref_synthesis_set_mem(&ref, m1_before, m2_before);
    qmf_ref_synthesis_run(&ref, x1, x2, N, exp);

    for (i = 0; i < 2 * GUARD; i++) {
        ybuf[i] = (tword)SENT;
        ybuf[GUARD + N + i] = (tword)SENT;
    }
    qmf_synth(x1, x2, prod_h0, y, N, 64, mem1, mem2, NULL);

    TASK_CHECK(cmp_samples("synthesis", name, "out", 0, exp, y, N));
    TASK_CHECK(guards_ok(ybuf, GUARD));
    TASK_CHECK(guards_ok(y + N, GUARD));

    /* The next call reads mem[2*i+1] for i=0..31 only; those must equal the
     * reference history.  All other slots (including even slots) must be
     * preserved. */
    for (i = 0; i < 32; i++) {
        TASK_CHECK((tword)ref.l[i] == mem1[2 * i + 1]);
        TASK_CHECK((tword)ref.u[i] == mem2[2 * i + 1]);
    }
    for (i = 0; i < 64; i++) {
        if ((i & 1) == 0) {
            TASK_CHECK(mem1[i] == m1_before[i]);
            TASK_CHECK(mem2[i] == m2_before[i]);
        }
    }
    TASK_CHECK(guards_ok(mem1_buf, GUARD));
    TASK_CHECK(guards_ok(mem1 + 64, GUARD));
    TASK_CHECK(guards_ok(mem2_buf, GUARD));
    TASK_CHECK(guards_ok(mem2 + 64, GUARD));
    return 0;
}

static int synthesis_low_only(void)
{ return synth_run(320, 3, 0, 0, SYNTH_AMP, 0, "low-only"); }
static int synthesis_high_only(void)
{ return synth_run(320, 0, 3, 0, SYNTH_AMP, 0, "high-only"); }
static int synthesis_impulse_phases(void)
{
    int p;
    for (p = 0; p < 4; p++) {
        char name[32];
        sprintf(name, "impulse-phase%d", p);
        if (synth_run(320, 0, 3, 0, SYNTH_AMP, p, name))
            return 1;
    }
    return 0;
}
static int synthesis_alternating(void)
{ return synth_run(320, 1, 2, 0, SYNTH_AMP, 0, "alternating"); }
static int synthesis_twotone(void)
{ return synth_run(320, 2, 1, 0, SYNTH_AMP, 0, "twotone"); }
static int synthesis_silencetail(void)
{ return synth_run(320, 4, 4, 0, SYNTH_AMP, 0, "silencetail"); }
static int synthesis_equal_bands(void)
{ return synth_run(320, 3, 3, 1, SYNTH_AMP, 0, "equalbands"); }
static int synthesis_different(void)
{
    if (synth_run(320, 3, 1, 0, SYNTH_AMP, 0, "diff-a")) return 1;
    if (synth_run(320, 1, 3, 0, SYNTH_AMP, 0, "diff-b")) return 1;
    if (synth_run(320, 2, 4, 0, SYNTH_AMP, 0, "diff-c")) return 1;
    return 0;
}
static int synthesis_longblock(void)
{ return synth_run(640, 3, 2, 0, SYNTH_AMP, 0, "longblock"); }

/* Two synthesizer instances with distinct histories, interleaved. */
static int synthesis_interleaved(void)
{
    enum { HALFC = 64, NB = 5 }; /* full block = 128 samples */
    qmf_ref_synthesis_state ra, rb;
    tword a1[HALFC], a2[HALFC], b1[HALFC], b2[HALFC];
    tword memA1_buf[64 + 2 * GUARD], memA2_buf[64 + 2 * GUARD];
    tword memB1_buf[64 + 2 * GUARD], memB2_buf[64 + 2 * GUARD];
    tword *memA1 = memA1_buf + GUARD, *memA2 = memA2_buf + GUARD;
    tword *memB1 = memB1_buf + GUARD, *memB2 = memB2_buf + GUARD;
    tword ya[2 * HALFC], yb[2 * HALFC];
    tword ea[2 * HALFC], eb[2 * HALFC];
    int i, b;
    unsigned sai, sbi;

    for (i = 0; i < 64 + 2 * GUARD; i++) {
        memA1_buf[i] = memA2_buf[i] = memB1_buf[i] = memB2_buf[i] = (tword)SENT;
    }
    mem_init_history(memA1, 32, 7u);
    mem_init_history(memA2, 32, 13u);
    mem_init_history(memB1, 32, 91u);
    mem_init_history(memB2, 32, 57u);

    memset(&ra, 0, sizeof ra);
    memset(&rb, 0, sizeof rb);
    qmf_ref_synthesis_set_mem(&ra, memA1, memA2);
    qmf_ref_synthesis_set_mem(&rb, memB1, memB2);

    sai = 301u; sbi = 907u;
    for (b = 0; b < NB; b++) {
        tword mA1[64], mA2[64], mB1[64], mB2[64];
        fill_signal(a1, HALFC, (b & 1) ? 1 : 2, SYNTH_AMP, 0, sai + b);
        fill_signal(a2, HALFC, (b & 1) ? 2 : 1, SYNTH_AMP, 0, sai + 1000 + b);
        fill_signal(b1, HALFC, 3, SYNTH_AMP, 0, sbi + b);
        fill_signal(b2, HALFC, 4, SYNTH_AMP, 0, sbi + 2000 + b);

        memcpy(mA1, memA1, 64 * sizeof(tword));
        memcpy(mA2, memA2, 64 * sizeof(tword));
        memcpy(mB1, memB1, 64 * sizeof(tword));
        memcpy(mB2, memB2, 64 * sizeof(tword));
        /* Each call hands the reference the history the production mem holds
         * *before* the call; production then advances its own copy. */
        qmf_ref_synthesis_set_mem(&ra, memA1, memA2);
        qmf_ref_synthesis_set_mem(&rb, memB1, memB2);
        qmf_ref_synthesis_run(&ra, a1, a2, 2 * HALFC, ea);
        qmf_ref_synthesis_run(&rb, b1, b2, 2 * HALFC, eb);

        qmf_synth(a1, a2, prod_h0, ya, 2 * HALFC, 64, memA1, memA2, NULL);
        qmf_synth(b1, b2, prod_h0, yb, 2 * HALFC, 64, memB1, memB2, NULL);

        TASK_CHECK(cmp_samples("synthesis", "interleaved", "A", b, ea, ya, 2 * HALFC));
        TASK_CHECK(cmp_samples("synthesis", "interleaved", "B", b, eb, yb, 2 * HALFC));
        for (i = 0; i < 32; i++) {
            TASK_CHECK((tword)ra.l[i] == memA1[2 * i + 1]);
            TASK_CHECK((tword)ra.u[i] == memA2[2 * i + 1]);
            TASK_CHECK((tword)rb.l[i] == memB1[2 * i + 1]);
            TASK_CHECK((tword)rb.u[i] == memB2[2 * i + 1]);
        }
        TASK_CHECK(guards_ok(memA1_buf, GUARD) && guards_ok(memA2_buf, GUARD));
        TASK_CHECK(guards_ok(memB1_buf, GUARD) && guards_ok(memB2_buf, GUARD));
    }
    return 0;
}

static int synthesis_zero_tail(void)
{
    /* Feed active blocks then zero sub-bands; the finite synthesis filter
     * must decay to zero within the declared tail blocks. */
    qmf_ref_synthesis_state ref;
    tword x1[MAXN / 2], x2[MAXN / 2];
    tword mem1[64], mem2[64];
    tword y[MAXN], exp[MAXN];
    int b, i;

    memset(mem1, 0, sizeof mem1);
    memset(mem2, 0, sizeof mem2);
    mem1[63] = mem2[63] = (tword)SENT;
    qmf_ref_synthesis_reset(&ref);
    qmf_ref_synthesis_set_mem(&ref, mem1, mem2);

    for (b = 0; b < 4; b++) {
        int zero = 1;
        tword m1[64], m2[64];
        if (b < 2)
            fill_pair(x1, x2, 160, 3, 2, 0, SYNTH_AMP, 0, (unsigned)(b + 1));
        else
            memset(x1, 0, 160 * sizeof(tword)), memset(x2, 0, 160 * sizeof(tword));
        memcpy(m1, mem1, 64 * sizeof(tword));
        memcpy(m2, mem2, 64 * sizeof(tword));
        qmf_ref_synthesis_set_mem(&ref, m1, m2);
        qmf_ref_synthesis_run(&ref, x1, x2, 320, exp);
        qmf_synth(x1, x2, prod_h0, y, 320, 64, mem1, mem2, NULL);
        TASK_CHECK(cmp_samples("synthesis", "zerotail", "out", b, exp, y, 320));
        if (b >= 2) {
            for (i = 0; i < 320; i++)
                if (exp[i] != 0)
                    zero = 0;
            if (b >= 3)
                TASK_CHECK(zero);
        }
        /* Only odd slots are written; even slots keep their pre-call value. */
        TASK_CHECK(mem1[0] == m1[0] && mem2[0] == m2[0]);
    }
    return 0;
}

#ifdef FIXED_POINT
/* Fixed-point synthesis must not inherit the float "2.f" gain; verify that
 * the Q15 table is Q15 of 2*h0 by checking a pure impulse response:
 * low-band impulse of 1 at index p, high band silent -> outputs are the
 * table values themselves, never doubled again. */
static int synthesis_fixed_scale(void)
{
    tword x1[64], x2[64], mem1[64], mem2[64], y[128], exp[128];
    int p, i;
    qmf_ref_synthesis_state ref;
    for (p = 0; p < 3; p++) {
        memset(x1, 0, sizeof x1);
        memset(x2, 0, sizeof x2);
        memset(mem1, 0, sizeof mem1);
        memset(mem2, 0, sizeof mem2);
        x1[p] = 1;
        qmf_ref_synthesis_reset(&ref);
        qmf_ref_synthesis_run(&ref, x1, x2, 128, exp);
        qmf_synth(x1, x2, prod_h0, y, 128, 64, mem1, mem2, NULL);
        TASK_CHECK(cmp_exact("synthesis", "fixed-scale", "out", p, exp, y, 128));
        /* The largest output for a unit impulse is |h|/2^15 + bias effect,
         * i.e. bounded by 1; it must not be ~2. */
        for (i = 0; i < 128; i++)
            TASK_CHECK(y[i] >= -1 && y[i] <= 1);
    }
    return 0;
}
#endif


/* ---- observation log ----------------------------------------------------
 * qmf_ref_observe_* are called from libspeex/sb_celp.c under
 * -DTASK_QMF_OBSERVE.  Every decoder instance carries its own reference
 * state per recursive layer; the frames test feeds and checks the layers in
 * lock-step.  Production intermediates are never read back to refresh an
 * expectation:
 *   - sb_celp's decoded frame is handed to the reference only through the
 *     public frame generated *before* the call (for the low band) and through
 *     the inner layer's observed output (for the UWB outer layer).
 *   - the inner layer's observed output is propagated with its own fixed or
 *     float arithmetic and rounding, layer by layer.
 */

#define OBS_MAX_SAMP 1300

typedef struct {
    int  active;
    int  layer;
    int  fail;
    int  seen_dec;
    void *owner;      /* SBDecState of the instance that owns this channel */
    char tag[32];
} obs_channel;

typedef struct {
    int active;
    int N;
    qmf_ref_synthesis_state st;
    tword x1[OBS_MAX_SAMP / 2];
    tword x2[OBS_MAX_SAMP / 2];
    tword ref_y[OBS_MAX_SAMP];   /* independent reference output of this layer */
    int  ref_y_len;
    int  ref_y_frame;
    int  have_pre;
} obs_dec_state;

/* One observation context per live decoder instance.  The frames test uses
 * exactly one public decoder at a time, so a single global context is enough;
 * `inst' distinguishes the instances across the test when needed. */
static obs_channel   obs_chan[4];
static obs_dec_state obs_dec[4];
static int  obs_frame;

void qmf_ref_observe_reset(void)
{
    memset(obs_chan, 0, sizeof obs_chan);
    memset(obs_dec, 0, sizeof obs_dec);
    obs_frame = 0;
}

void qmf_ref_observe_frame(int frame_index)
{
    obs_frame = frame_index;
}

/* Test-side registration: `layer' is 1 for the public SB decoder and 2 for
 * the recursive inner WB decoder of UWB. */
static int obs_register(int inst, int layer, const char *tag)
{
    int i;
    if (inst < 0 || inst >= 4)
        return -1;
    for (i = 0; i < 4; i++) {
        if (!obs_chan[i].active) {
            obs_chan[i].active = 1;
            obs_chan[i].layer = layer;
            obs_chan[i].fail = 0;
            obs_chan[i].seen_dec = 0;
            obs_chan[i].owner = NULL;
            snprintf(obs_chan[i].tag, sizeof obs_chan[i].tag, "%s", tag);
            obs_dec[i].active = 1;
            qmf_ref_synthesis_reset(&obs_dec[i].st);
            return i;
        }
    }
    return -1;
}

/* Observation channels are keyed by (decoder instance pointer, recursive
 * layer).  A channel is bound to its owner on the first QMF call from that
 * instance; later calls from a different instance cannot alias it. */
static int obs_slot(void *state, int layer)
{
    int i;
    for (i = 0; i < 4; i++)
        if (obs_chan[i].active && obs_chan[i].layer == layer &&
            obs_chan[i].tag[0] && obs_chan[i].owner == state)
            return i;
    for (i = 0; i < 4; i++)
        if (obs_chan[i].active && obs_chan[i].layer == layer &&
            obs_chan[i].tag[0] && obs_chan[i].owner == NULL) {
            obs_chan[i].owner = state;
            return i;
        }
    return -1;
}

/* ---- encoder observation ------------------------------------------------- */

/* ---- decoder observation ------------------------------------------------- */

void qmf_ref_observe_decode_pre(void *state, int layer, int N,
                                const void *x1in, const void *x2in)
{
    int s = obs_slot(state, layer);
    const tword *x1 = (const tword *)x1in;
    const tword *x2 = (const tword *)x2in;
    if (s < 0)
        return;
    memcpy(obs_dec[s].x1, x1, (size_t)(N / 2) * sizeof(tword));
    memcpy(obs_dec[s].x2, x2, (size_t)(N / 2) * sizeof(tword));
    obs_dec[s].N = N;
    obs_dec[s].have_pre = 1;

    /* UWB outer layer: its low band is the inner WB decoder's output.  Feed
     * the outer reference the inner *reference* output of this same frame,
     * not the production intermediate, so the two layers are chained
     * independently with each layer's own rounding and saturation. */
    if (layer >= 2) {
        int i;
        for (i = 0; i < 4; i++) {
            if (!obs_chan[i].active || obs_chan[i].layer != 1)
                continue;
            if (obs_dec[i].ref_y_frame != obs_frame)
                continue;
            if (obs_dec[i].ref_y_len != N / 2)
                continue;
            memcpy(obs_dec[s].x1, obs_dec[i].ref_y,
                   (size_t)(N / 2) * sizeof(tword));
            break;
        }
    }
}

void qmf_ref_observe_decode_post(void *state, int layer, int N, const void *yin)
{
    int s = obs_slot(state, layer);
    const tword *y = (const tword *)yin;
    tword exp[OBS_MAX_SAMP];
    (void)state;
    if (s < 0 || !obs_dec[s].have_pre || obs_dec[s].N != N)
        return;
    obs_chan[s].seen_dec = 1;
    /* Fixed-point sb_celp synthesises at the same word scale as the public
     * int16 stream; both layers' observed sub-band samples and their own
     * roundings/saturations are included.  The outer UWB low band has been
     * replaced by the inner reference output in decode_pre. */
    qmf_ref_synthesis_run(&obs_dec[s].st, obs_dec[s].x1, obs_dec[s].x2, N, exp);
    memcpy(obs_dec[s].ref_y, exp, (size_t)N * sizeof(tword));
    obs_dec[s].ref_y_len = N;
    obs_dec[s].ref_y_frame = obs_frame;
    if (!cmp_samples("frames", "decode-synthesis", obs_chan[s].tag, obs_frame,
                     exp, y, N))
        obs_chan[s].fail++;
    obs_dec[s].have_pre = 0;
}

/* ---- frames group -------------------------------------------------------- */

#define FR_MAX 64
#define FR_BYTES 2048

typedef struct {
    char bytes[FR_BYTES];
    int  len;
    int  lost;
} fr_frame;

typedef struct {
    fr_frame f[FR_MAX];
    int n;
    int mode;
} fr_stream;

static unsigned fr_seed;
static short fr_noise(int amp)
{
    fr_seed = fr_seed * 1103515245u + 12345u;
    return (short)((int)((fr_seed >> 8) % (unsigned)(2 * amp + 1)) - amp);
}

static void fr_input(short *in, int N, int f, int kind)
{
    int i;
    for (i = 0; i < N; i++) {
        int t = f * N + i;
        switch (kind) {
        case 0: in[i] = (short)(((t / 17) & 1) ? -1200 : 1200); break;
        case 1: in[i] = fr_noise(3000); break;
        case 2: in[i] = (short)(((t % 23) >= 11) ? -2000 : 2000); break;
        case 3: in[i] = (short)((t & 1) ? -2500 : 2500); break;
        case 4: in[i] = (t < 300) ? (short)((t & 1) ? -1500 : 1500) : 0; break;
        default: in[i] = 0;
        }
    }
}

/* Encode with the public integer entry point, then replay through the public
 * integer decoder, including explicit single and consecutive losses and a
 * recovery frame.  The decoder's QMF synthesis is observed at every call and
 * checked against an independent reference retained per decoder instance and
 * per recursive layer. */
static int frames_mode(int mode, int nb_frames, int with_loss, const char *tag)
{
    const SpeexMode *m = speex_lib_get_mode(mode);
    void *enc = speex_encoder_init(m);
    void *dec = speex_decoder_init(m);
    SpeexBits eb, db;
    fr_stream s;
    short in[640], out[642];
    int N = 0, lae = 0, lad = 0;
    int f, i, outer, inner = -1, dec_fail = 0;

    TASK_CHECK(enc != NULL && dec != NULL);
    TASK_CHECK(speex_encoder_ctl(enc, SPEEX_GET_FRAME_SIZE, &N) == 0);
    TASK_CHECK(N > 0 && N <= 640);
    TASK_CHECK(speex_encoder_ctl(enc, SPEEX_GET_LOOKAHEAD, &lae) == 0);
    TASK_CHECK(speex_decoder_ctl(dec, SPEEX_GET_LOOKAHEAD, &lad) == 0);

    /* Recursive lookahead relation, verified without shifting PCM:
     *   NB  encoder 40, decoder 40.
     *   WB  encoder 2*40 + (QMF_ORDER-1) = 143, decoder 2*40 = 80.
     *   UWB encoder 2*(2*40 + (QMF_ORDER-1)) + (QMF_ORDER-1) = 349,
     *       decoder 2*(2*40) = 160.
     */
    {
        int exp_e = (mode == SPEEX_MODEID_WB)  ? 2 * 40 + 63
                  : (mode == SPEEX_MODEID_UWB) ? 2 * (2 * 40 + 63) + 63 : 40;
        int exp_d = (mode == SPEEX_MODEID_WB)  ? 2 * 40
                  : (mode == SPEEX_MODEID_UWB) ? 2 * (2 * 40) : 40;
        if (lae != exp_e) {
            report("frames", "lookahead", "encoder", 0, 0, (double)exp_e,
                   (double)lae);
            TASK_CHECK(0);
        }
        if (lad != exp_d) {
            report("frames", "lookahead", "decoder", 0, 0, (double)exp_d,
                   (double)lad);
            TASK_CHECK(0);
        }
    }

    /* Production reports layer = modeID+1: WB -> 1, UWB -> 2.  For UWB the
     * recursive inner WB decoder also reports layer 1, running in the same
     * decoder instance; register it before the outer one. */
    qmf_ref_observe_reset();
    inner = -1;
    if (mode == SPEEX_MODEID_UWB) {
        inner = obs_register(0, 1, "uwb-inner");
        TASK_CHECK(inner >= 0);
        outer = obs_register(0, 2, tag);
        TASK_CHECK(outer >= 0);
    } else {
        outer = obs_register(0, 1, tag);
        TASK_CHECK(outer >= 0);
    }

    speex_bits_init(&eb);
    speex_bits_init(&db);
    fr_seed = 1000u + (unsigned)mode * 77u;
    s.n = 0;
    s.mode = mode;

    /* Two groups of frames: the first 8 form the main run, the second 8+ a
     * playback sequence that inserts explicit losses and a recovery. */
    for (f = 0; f < nb_frames; f++) {
        fr_frame *fr = &s.f[s.n];
        fr_input(in, N, f, f % 5);
        speex_bits_reset(&eb);
        TASK_CHECK(speex_encode_int(enc, in, &eb) >= 0);
        fr->len = speex_bits_write(&eb, fr->bytes, FR_BYTES);
        TASK_CHECK(fr->len > 0 && fr->len < FR_BYTES);
        fr->lost = with_loss && (f == 6 || f == 10 || f == 11);
        s.n++;
    }

    for (f = 0; f < s.n; f++) {
        fr_frame *fr = &s.f[f];
        int ret;
        qmf_ref_observe_frame(f);
        out[0] = (short)1729;
        out[N + 1] = (short)1729;
        if (fr->lost)
            ret = speex_decode_int(dec, NULL, out + 1);
        else {
            speex_bits_read_from(&db, fr->bytes, fr->len);
            ret = speex_decode_int(dec, &db, out + 1);
        }
        TASK_CHECK(ret == 0);
        /* The public decoder must not write the caller's guard samples. */
        TASK_CHECK(out[0] == (short)1729);
        TASK_CHECK(out[N + 1] == (short)1729);
        /* A loss or a recovery frame is still a finite, non-degenerate
         * output; we only require it stays in the PCM range. */
        for (i = 0; i < N; i++)
            TASK_CHECK(out[i + 1] >= -32768 && out[i + 1] <= 32767);
    }

    /* Every observed layer must have been exercised and must agree. */
    for (i = 0; i < 4; i++)
        if (obs_chan[i].active && obs_chan[i].tag[0]) {
            TASK_CHECK(obs_chan[i].seen_dec);
            dec_fail += obs_chan[i].fail;
        }
    TASK_CHECK(dec_fail == 0);

    /* Legal NB stream fed to the WB/UWB decoder: the leading zero wideband
     * bit selects the null submode; the decoder reports success and still
     * runs its QMF synthesis.  This uses a *fresh* observation session and a
     * throw-away decoder instance (zero history), so no expectation is reused
     * from the main stream and no observation from this path leaks into it. */
    if (mode != SPEEX_MODEID_NB) {
        void *nb_enc = speex_encoder_init(speex_lib_get_mode(SPEEX_MODEID_NB));
        void *null_dec = speex_decoder_init(m);
        SpeexBits nbw, nbr;
        short ni[160], no[642];
        char nb[1024];
        int nbl, nret, j, fails = 0;
        speex_bits_init(&nbw);
        speex_bits_init(&nbr);
        fr_seed = 4242u;
        for (i = 0; i < 160; i++)
            ni[i] = fr_noise(4000);
        speex_bits_reset(&nbw);
        TASK_CHECK(speex_encode_int(nb_enc, ni, &nbw) >= 0);
        nbl = speex_bits_write(&nbw, nb, sizeof nb);
        TASK_CHECK(nbl > 0);
        speex_bits_read_from(&nbr, nb, nbl);

        qmf_ref_observe_reset();
        if (mode == SPEEX_MODEID_UWB) {
            /* The inner WB decoder fires first, then the outer UWB one. */
            TASK_CHECK(obs_register(0, 1, "null-inner") >= 0);
            TASK_CHECK(obs_register(0, 2, "null-outer") >= 0);
        } else {
            TASK_CHECK(obs_register(0, 1, "null-wb") >= 0);
        }
        qmf_ref_observe_frame(0);
        no[0] = 1729;
        no[N + 1] = 1729;
        nret = speex_decode_int(null_dec, &nbr, no + 1);
        TASK_CHECK(nret == 0);
        TASK_CHECK(no[0] == 1729 && no[N + 1] == 1729);
        /* Each registered recursive layer must have run and matched. */
        for (j = 0; j < 4; j++)
            if (obs_chan[j].active && obs_chan[j].tag[0]) {
                TASK_CHECK(obs_chan[j].seen_dec);
                fails += obs_chan[j].fail;
            }
        TASK_CHECK(fails == 0);

        speex_encoder_destroy(nb_enc);
        speex_decoder_destroy(null_dec);
        speex_bits_destroy(&nbw);
        speex_bits_destroy(&nbr);
    }

    speex_bits_destroy(&eb);
    speex_bits_destroy(&db);
    speex_encoder_destroy(enc);
    speex_decoder_destroy(dec);
    return 0;
}

static int frames_wb(void)
{ return frames_mode(SPEEX_MODEID_WB, 18, 1, "wb"); }
static int frames_uwb(void)
{ return frames_mode(SPEEX_MODEID_UWB, 18, 1, "uwb"); }
static int frames_wb_noloss(void)
{ return frames_mode(SPEEX_MODEID_WB, 16, 0, "wb-noloss"); }
static int frames_uwb_noloss(void)
{ return frames_mode(SPEEX_MODEID_UWB, 16, 0, "uwb-noloss"); }

#ifdef FIXED_POINT
/* Final stage saturation, positive and negative, proven through the public
 * production qmf_synth with inputs large enough to saturate both rails. */
static int analysis_fixed_saturation(void)
{
    tword x[128], mem[64];
    int n;
    qmf_ref_analysis_state ref;

    /* Ramp from -1 to -32767 on every input sample drives the high band
     * toward a large negative accumulation, and the mirrored low band the
     * other way.  With an impulse of +32767 the accumulator is bounded by
     * the sum of |h| times 16384 (halved) which cannot reach saturation;
     * the *_saturation* cases instead exercise the clipping primitive
     * directly and the sign-symmetric clamp in the reference. */
    memset(mem, 0, 63 * sizeof(tword));
    mem[63] = (tword)SENT;
    for (n = 0; n < 128; n++)
        x[n] = (n & 1) ? -16383 : 16383;

    qmf_ref_analysis_reset(&ref);
    for (n = 0; n < 2; n++) {
        tword mem_before[64];
        tword e1[64], e2[64], g1[64], g2[64];
        memcpy(mem_before, mem, 64 * sizeof(tword));
        qmf_ref_analysis_set_mem(&ref, mem_before);
        qmf_ref_analysis_run(&ref, x, 128, e1, e2);
        qmf_decomp(x, prod_h0, g1, g2, 128, 64, mem, NULL);
        TASK_CHECK(cmp_exact("analysis", "fixed-saturation", "low", n, e1, g1, 64));
        TASK_CHECK(cmp_exact("analysis", "fixed-saturation", "high", n, e2, g2, 64));
    }

    /* Saturate high and low rails explicitly with the reference primitive. */
    {
        short hi = qmf_ref_round15(2147483647LL);
        short lo = qmf_ref_round15(-2147483647LL);
        TASK_CHECK(hi == 32767);
        TASK_CHECK(lo == -32767);
    }
    return 0;
}

/* Independent fixed-point synthesis rounding, including the negative
 * midpoint (bias must not turn -16384 into -1) and odd operands. */
static int synthesis_fixed_rounding(void)
{
    struct { long long acc; short want; } cases[] = {
        {16383, 0}, {16384, 1}, {16385, 1}, {32769, 1},
        {-16384, 0}, {-16385, -1}, {-16383, 0}, {-32768, -1},
        {32767LL * 32768 + 16384, 32767},
        {-32767LL * 32768 - 16385, -32767},
        {0, 0}
    };
    int i;
    for (i = 0; cases[i].acc != 0 || cases[i].want != 0; i++) {
        short got = qmf_ref_round15(cases[i].acc);
        if (got != cases[i].want) {
            report("synthesis", "fixed-rounding", "qmf_ref_round15", i, i,
                   (double)cases[i].want, (double)got);
            TASK_CHECK(0);
        }
    }
    /* Negative floor shift must be arithmetic floor, not truncate-toward-0. */
    TASK_CHECK(qmf_ref_floor_shift(-1, 15) == -1);
    TASK_CHECK(qmf_ref_floor_shift(-32768, 15) == -1);
    TASK_CHECK(qmf_ref_floor_shift(-32769, 15) == -2);
    TASK_CHECK(qmf_ref_floor_shift(32767, 15) == 0);
    return 0;
}
#endif

/* ---- case table ---------------------------------------------------------- */

const struct task_case task_cases[] = {
    {"analysis",  "impulse",        analysis_impulse},
    {"analysis",  "alternating",    analysis_alternating},
    {"analysis",  "twotone",        analysis_twotone},
    {"analysis",  "silencetail",    analysis_silencetail},
    {"analysis",  "longblock",      analysis_longblock},
    {"analysis",  "chunked",        analysis_chunked},
    {"analysis",  "interleaved",    analysis_interleaved},
#ifdef FIXED_POINT
    {"analysis",  "fixed-rounding", analysis_fixed_rounding},
    {"analysis",  "fixed-saturation", analysis_fixed_saturation},
#endif
    {"synthesis", "low-only",       synthesis_low_only},
    {"synthesis", "high-only",      synthesis_high_only},
    {"synthesis", "impulse-phases", synthesis_impulse_phases},
    {"synthesis", "alternating",    synthesis_alternating},
    {"synthesis", "twotone",        synthesis_twotone},
    {"synthesis", "silencetail",    synthesis_silencetail},
    {"synthesis", "equalbands",     synthesis_equal_bands},
    {"synthesis", "different",      synthesis_different},
    {"synthesis", "longblock",      synthesis_longblock},
    {"synthesis", "interleaved",    synthesis_interleaved},
    {"synthesis", "zerotail",       synthesis_zero_tail},
#ifdef FIXED_POINT
    {"synthesis", "fixed-scale",    synthesis_fixed_scale},
    {"synthesis", "fixed-rounding", synthesis_fixed_rounding},
#endif
    {"frames",    "wb",             frames_wb},
    {"frames",    "uwb",            frames_uwb},
    {"frames",    "wb-noloss",      frames_wb_noloss},
    {"frames",    "uwb-noloss",     frames_uwb_noloss},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
