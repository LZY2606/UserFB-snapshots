/*
 * qmf_contract.c - Independent numerical contract tests for the Speex QMF.
 *
 * Three registered groups (see task_support/check.h and task_support/driver.c):
 *   analysis  - production qmf_decomp() vs tests/qmf_reference.c direct
 *               64-tap low-pass / mirror-high-pass + decimation definition
 *   synthesis - production qmf_synth() vs the independent zero-inserted
 *               64-tap low/high convolution reference
 *   frames    - public speex_encode_int/speex_decode_int WB/UWB chains with
 *               the TASK_QMF_OBSERVE read-only hooks in libspeex/sb_celp.c
 *
 * The reference never calls the production QMF and this file never uses the
 * analysis+synthesis round trip as evidence.  Every real numeric comparison
 * is routed through TASK_CHECK; a content divergence prints
 * CONTENT_MISMATCH (config, layer, frame, first expected/actual sample) and
 * then fails the case with TASK_CHECK(0), which makes the task driver exit
 * with status 4 (the mutant-detection contract of task_support/verify.sh).
 *
 * This file defines task_cases/task_case_count; it deliberately contains no
 * main().
 */

#include "task_support/check.h"
#include "qmf_reference.h"
#include "filters.h"

#include <speex/speex.h>
#include <speex/speex_bits.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define QMF_C_GUARD      8     /* canary shorts around guarded QMF memory */
#define QMF_C_TAIL_N     256   /* zero tail block length (multiple of 4) */
#define QMF_C_TAIL_BLOCKS 4     /* zero blocks fed to flush the 64-tap tail */
#define QMF_C_MAX_N      640   /* largest production QMF N (UWB frame) */
#define QMF_C_OUT_GUARD  16    /* canary shorts around public decode output */
#define QMF_C_PI         3.14159265358979323846

/* ------------------------------------------------------------------ */
/* Production-typed copy of the h0 format constant.                    */
/* Source: libspeex/sb_celp.c, `static const spx_word16_t h0[64]`     */
/* (Speex 1.2.1, UPSTREAM.json).  Scale: FIXED_POINT integers are Q16  */
/* (exactly round(h0_float*65536), verified by the coefficient case);  */
/* FLOATING_POINT entries are the decimal float literals.  The wide    */
/* independent reference keeps its own qmf_ref_h0_q16 /               */
/* qmf_ref_h0_float copies; this table exists only so the contract can */
/* drive the production entry points with the same format constant the */
/* recursive layer uses (the real sb_celp.c table is static).          */
/* ------------------------------------------------------------------ */
#ifdef FIXED_POINT
static const spx_word16_t qmf_h0_prod[QMF_REF_ORDER] = {
      2,  -7,  -7,  18,  15, -39, -25,  75,
     35, -130, -41, 212,  38, -327, -17, 483,
    -32, -689, 124, 956, -283, -1307, 543, 1780,
   -973, -2467, 1733, 3633, -3339, -6409, 9059, 30153,
   30153, 9059, -6409, -3339, 3633, 1733, -2467, -973,
    1780, 543, -1307, -283, 956, 124, -689, -32,
     483, -17, -327,  38, 212, -41, -130, 35,
      75, -25, -39,  15,  18,  -7,  -7,   2
};
#else
static const spx_word16_t qmf_h0_prod[QMF_REF_ORDER] = {
   3.596189e-05f, -0.0001123515f,
   -0.0001104587f, 0.0002790277f,
   0.0002298438f, -0.0005953563f,
   -0.0003823631f, 0.00113826f,
   0.0005308539f, -0.001986177f,
   -0.0006243724f, 0.003235877f,
   0.0005743159f, -0.004989147f,
   -0.0002584767f, 0.007367171f,
   -0.0004857935f, -0.01050689f,
   0.001894714f, 0.01459396f,
   -0.004313674f, -0.01994365f,
   0.00828756f, 0.02716055f,
   -0.01485397f, -0.03764973f,
   0.026447f, 0.05543245f,
   -0.05095487f, -0.09779096f,
   0.1382363f, 0.4600981f,
   0.4600981f, 0.1382363f,
   -0.09779096f, -0.05095487f,
   0.05543245f, 0.026447f,
   -0.03764973f, -0.01485397f,
   0.02716055f, 0.00828756f,
   -0.01994365f, -0.004313674f,
   0.01459396f, 0.001894714f,
   -0.01050689f, -0.0004857935f,
   0.007367171f, -0.0002584767f,
   -0.004989147f, 0.0005743159f,
   0.003235877f, -0.0006243724f,
   -0.001986177f, 0.0005308539f,
   0.00113826f, -0.0003823631f,
   -0.0005953563f, 0.0002298438f,
   0.0002790277f, -0.0001104587f,
   -0.0001123515f, 3.596189e-05f
};
#endif

/* Non-uniform chunk schedules: every block length is a multiple of 4 and
 * at least 64 (so a synthesis block carries >= 32 band samples, matching
 * the production interface regime N in {320,640}, M=64).  Sched A has 28
 * blocks (sum 6144), sched B has 24 (sum 5332). */
static const int SCHED_A[28] = {
    64,  96, 128, 160, 192, 256, 320, 112, 176, 240, 80, 144, 208, 288, 384, 448,
    64,  96, 128, 160, 192, 256, 320, 128, 224, 352, 416, 512
};
static const int SCHED_B[24] = {
    72, 120, 168, 200, 248, 300, 360, 104, 152, 216, 88, 136,
    196, 260, 340, 420, 96, 144, 208, 280, 360, 480, 128, 256
};
#define SCHED_A_COUNT 28
#define SCHED_B_COUNT 24

static const spx_word16_t QMF_C_CANARY = (spx_word16_t)0x5a5a;

/* ------------------------------------------------------------------ */
/* Diagnostics and comparison                                          */
/* ------------------------------------------------------------------ */

static void qc_report_mismatch(const char *layer, int frame,
                               double expected, double actual)
{
    printf("CONTENT_MISMATCH config=%s layer=%s frame=%d expected=%.6f actual=%.6f\n",
           QREF_CONFIG_NAME, layer, frame, expected, actual);
    fflush(stdout);
}

/* Compare two reference-representation arrays.  Fixed config is pointwise
 * exact over wide integers; float config uses the mandated
 * 2e-5*(1+max|reference|) double-accumulation tolerance.  On the first
 * divergence the required record is printed and TASK_CHECK(0) aborts the
 * case (driver maps a nonzero case return to exit code 4). */
static int qc_compare_q(const char *layer, int frame,
                         const qref_sample_t *expected,
                         const qref_sample_t *actual, int count)
{
    double ref_max = 0.0;
    int i;
    for (i = 0; i < count; ++i) {
        double v = fabs((double)expected[i]);
        if (v > ref_max) ref_max = v;
    }
#ifdef FIXED_POINT
    /* Fixed configuration compares wide integers pointwise exactly. */
    for (i = 0; i < count; ++i) {
        if ((int32_t)expected[i] != (int32_t)actual[i]) {
            qc_report_mismatch(layer, frame,
                               (double)expected[i], (double)actual[i]);
            TASK_CHECK(0);
            return 1;
        }
    }
#else
    /* Float configuration: double accumulation tolerance per the task. */
    {
        double tol = qref_float_tolerance(ref_max);
        for (i = 0; i < count; ++i) {
            if (fabs((double)actual[i] - (double)expected[i]) > tol) {
                qc_report_mismatch(layer, frame,
                                   (double)expected[i], (double)actual[i]);
                TASK_CHECK(0);
                return 1;
            }
        }
    }
#endif
    return 0;
}

/* Compare an independent reference array against a production spx_word16_t
 * array (int16 in the fixed build, float in the float build). */
static int qc_compare_ref_spx(const char *layer, int frame,
                              const qref_sample_t *expected,
                              const spx_word16_t *prod, int count)
{
    qref_sample_t *actual = (qref_sample_t *)malloc((size_t)count * sizeof(qref_sample_t));
    int i, rc;
    if (!actual)
        return 1;
    for (i = 0; i < count; ++i)
        actual[i] = (qref_sample_t)prod[i];
    rc = qc_compare_q(layer, frame, expected, actual, count);
    free(actual);
    return rc;
}

/* Production-vs-production chunk/long equivalence (should be bit identical
 * in fixed; float allows only float32 ordering noise). */
static int qc_compare_spx_spx(const char *layer, int frame,
                              const spx_word16_t *expected,
                              const spx_word16_t *actual, int count)
{
    qref_sample_t *e = (qref_sample_t *)malloc((size_t)count * sizeof(qref_sample_t));
    qref_sample_t *a = (qref_sample_t *)malloc((size_t)count * sizeof(qref_sample_t));
    int i, rc;
    if (!e || !a) { free(e); free(a); return 1; }
    for (i = 0; i < count; ++i) {
        e[i] = (qref_sample_t)expected[i];
        a[i] = (qref_sample_t)actual[i];
    }
#ifdef FIXED_POINT
    rc = qc_compare_q(layer, frame, e, a, count);
#else
    {
        double rmax = 0.0;
        for (i = 0; i < count; ++i) { double v = fabs((double)e[i]); if (v > rmax) rmax = v; }
        double tol = 1.0e-7 * (1.0 + rmax);
        rc = 0;
        for (i = 0; i < count; ++i) {
            if (fabs((double)a[i] - (double)e[i]) > tol) {
                qc_report_mismatch(layer, frame, (double)e[i], (double)a[i]);
                TASK_CHECK(0);
                rc = 1;
                break;
            }
        }
    }
#endif
    free(e);
    free(a);
    return rc;
}

static int qc_guard_ok(const spx_word16_t *store)
{
    int g;
    for (g = 0; g < QMF_C_GUARD; ++g) {
        if (store[g] != QMF_C_CANARY)
            return 0;
        if (store[QMF_C_GUARD + QMF_REF_ORDER + g] != QMF_C_CANARY)
            return 0;
    }
    return 1;
}

static void qc_install_guards(spx_word16_t *store)
{
    int g;
    memset(store, 0, (size_t)(QMF_REF_ORDER + 2 * QMF_C_GUARD) * sizeof(spx_word16_t));
    for (g = 0; g < QMF_C_GUARD; ++g) {
        store[g] = QMF_C_CANARY;
        store[QMF_C_GUARD + QMF_REF_ORDER + g] = QMF_C_CANARY;
    }
}

/* ------------------------------------------------------------------ */
/* Deterministic input families                                        */
/* ------------------------------------------------------------------ */

static int qc_clamp16(int v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return v;
}

/* family 0: isolated impulses whose positions cycle through every input
 * phase modulo 64 (spacing 128 keeps the 64-tap responses disjoint), with
 * positive/negative odd and full-scale amplitudes.
 * family 1: alternating sign with amplitude segments and phase flips.
 * family 2: asymmetric dual-tone (two different variants).
 * family 3: tone followed by a long zero tail inside the master stream. */
static int qc_gen_wave(int family, int variant, int i, int total)
{
    switch (family) {
    case 0: {
        static const int amps[12] = {1, -1, 3, -3, 17, -17, 1000, -1000,
                                     32767, -32767, 30153, -30153};
        int j, phase, pos;
        if (i < 64)
            return 0;
        j = (i - 64) / 128;
        phase = (j * 7 + variant * 5) & 63;
        pos = 64 + j * 128 + phase;
        if (i == pos)
            return qc_clamp16(amps[j % 12]);
        return 0;
    }
    case 1: {
        int seg = i / 256;
        int amp;
        int sgn;
        switch (seg & 3) {
        case 0: amp = 1; break;
        case 1: amp = 7; break;
        case 2: amp = 1000; break;
        default: amp = 12000; break;
        }
        sgn = (i & 1) ? -1 : 1;
        if ((i / 64) & 1)
            sgn = -sgn;
        if (variant & 1)
            sgn = -sgn;
        return sgn * amp;
    }
    case 2: {
        double v;
        if (variant == 0)
            v = 1900.0 * sin(QMF_C_PI * 2.0 * 0.043 * i + 0.7)
              +  600.0 * cos(QMF_C_PI * 2.0 * 0.079 * i + 1.3)
              +  250.0 * sin(QMF_C_PI * 2.0 * 0.017 * i);
        else
            v = 1400.0 * sin(QMF_C_PI * 2.0 * 0.061 * i + 2.1)
              +  900.0 * cos(QMF_C_PI * 2.0 * 0.037 * i + 0.4)
              +  300.0 * cos(QMF_C_PI * 2.0 * 0.011 * i);
        return qc_clamp16((int)lround(v));
    }
    default: { /* family 3: silence tail */
        double v;
        if (i >= total - 256)
            return 0;
        v = (variant ? 1200.0 : 1800.0) * sin(QMF_C_PI * 2.0 * (variant ? 0.053 : 0.041) * i
                                               + variant * 1.7)
          + (variant ? 700.0 : 500.0) * cos(QMF_C_PI * 2.0 * 0.083 * i);
        return qc_clamp16((int)lround(v));
    }
    }
}

/* Signal used by the public-codec frames: modest amplitude deterministic
 * tones so the codec stays in its normal operating range. */
static spx_int16_t qc_frame_sample(long pos, int variant)
{
    double v = 1300.0 * sin(0.043 * pos + variant * 0.9)
             +  600.0 * cos(0.079 * pos + variant * 1.7)
             +  220.0 * sin(0.013 * pos + variant * 2.3);
    return (spx_int16_t)qc_clamp16((int)lround(v));
}

/* ================================================================== */
/* Group: analysis                                                     */
/* ================================================================== */

static int case_analysis_coefficient_table(void)
{
    int i;
    int64_t sum_q = 0, sum_even = 0, sum_odd = 0, sum_abs = 0;
    TASK_CHECK(QMF_REF_ORDER == 64);
    TASK_CHECK(QMF_REF_HALF == 32);

    for (i = 0; i < QMF_REF_ORDER; ++i) {
        int32_t q = qmf_ref_h0_q16[i];
        sum_q += q;
        sum_abs += (q < 0 ? -(int64_t)q : q);
        if (i & 1) sum_odd += q; else sum_even += q;

        /* The copied production-typed table must agree with the wide
         * reference copy in the active configuration. */
#ifdef FIXED_POINT
        TASK_CHECK((int32_t)qmf_h0_prod[i] == q);
#else
        TASK_CHECK((double)qmf_h0_prod[i] == (double)qmf_ref_h0_float[i]);
#endif
        /* Fixed integers are exactly the Q16 rendering of the float
         * literals (verified for every tap). */
        TASK_CHECK(labs((long)lroundf(qmf_ref_h0_float[i] * 65536.0f)
                        - (long)q) == 0);
        /* The prototype is symmetric (QMF linear-phase design). */
        TASK_CHECK(qmf_ref_h0_q16[i] == qmf_ref_h0_q16[QMF_REF_ORDER - 1 - i]);
    }
    /* Unity DC gain of the Q16 prototype: signed sum 65534 ~= 2*32767;
     * each polyphase parity half sums to 32767; L1 norm 129902. */
    TASK_CHECK(sum_q == 65534);
    TASK_CHECK(sum_even == 32767);
    TASK_CHECK(sum_odd == 32767);
    TASK_CHECK(sum_abs == 129902);
    TASK_CHECK(qmf_ref_h0_q16[31] == 30153);
    TASK_CHECK(qmf_ref_h0_q16[32] == 30153);
    printf("ANALYSIS_COEFFICIENTS taps=64 q16_sum=%lld l1=%lld scale=2^16 source=libspeex/sb_celp.c:h0\n",
           (long long)sum_q, (long long)sum_abs);
    return 0;
}

typedef struct {
    int family;
    int variant;
    const int *sched;
    int ns;
    int total;
    int16_t *x;
    spx_word16_t *long_lo;
    spx_word16_t *long_hi;
    qref_analysis *ref;
    spx_word16_t mem[QMF_REF_ORDER + 2 * QMF_C_GUARD];
    int block;       /* next schedule block */
    int pos;         /* master sample offset */
    int kpos;        /* concatenated long output offset */
    int tail;        /* zero tail blocks consumed */
    int blocks;
    int guard_bad;
    int tail_bad;
} ana_inst;

static void ana_destroy(ana_inst *a)
{
    if (!a) return;
    free(a->x);
    free(a->long_lo);
    free(a->long_hi);
    qref_analysis_destroy(a->ref);
}

/* Long-block reference-vs-production check for one analysis instance. */
static int ana_long_check(ana_inst *a)
{
    int i;
    spx_word16_t *xp = (spx_word16_t *)malloc((size_t)a->total * sizeof(spx_word16_t));
    qref_sample_t *xr = (qref_sample_t *)malloc((size_t)a->total * sizeof(qref_sample_t));
    spx_word16_t lmem[QMF_REF_ORDER];
    qref_sample_t *rlo = (qref_sample_t *)malloc((size_t)(a->total / 2) * sizeof(qref_sample_t));
    qref_sample_t *rhi = (qref_sample_t *)malloc((size_t)(a->total / 2) * sizeof(qref_sample_t));
    qref_analysis *rl;
    char layer[96];
    int rc = 0;
    if (!xp || !xr || !rlo || !rhi) { free(xp); free(xr); free(rlo); free(rhi); return 1; }
    for (i = 0; i < a->total; ++i) {
        xp[i] = (spx_word16_t)a->x[i];
        xr[i] = (qref_sample_t)a->x[i];
    }
    memset(lmem, 0, sizeof(lmem));
    qmf_decomp(xp, qmf_h0_prod, a->long_lo, a->long_hi,
               a->total, QMF_REF_ORDER, lmem, NULL);
    rl = qref_analysis_create();
    qref_analysis_process(rl, xr, a->total, rlo, rhi);
    qref_analysis_destroy(rl);
    snprintf(layer, sizeof(layer), "analysis-long-low family=%d", a->family);
    if (qc_compare_ref_spx(layer, -1, rlo, a->long_lo, a->total / 2)) rc = 1;
    if (!rc) {
        snprintf(layer, sizeof(layer), "analysis-long-high family=%d", a->family);
        if (qc_compare_ref_spx(layer, -1, rhi, a->long_hi, a->total / 2)) rc = 1;
    }
    free(xp); free(xr); free(rlo); free(rhi);
    return rc;
}

/* One non-uniform chunk (or one flush tail block) for an analysis instance. */
static int ana_step(ana_inst *a, int seq)
{
    int n, is_tail, nb, k, g;
    spx_word16_t *pb;
    qref_sample_t *xb, *rlo, *rhi, rmem[QMF_REF_ORDER];
    spx_word16_t *plo, *phi, *m;
    char layer[96];

    if (a->block < a->ns) {
        n = a->sched[a->block];
        is_tail = 0;
    } else if (a->tail < QMF_C_TAIL_BLOCKS) {
        n = QMF_C_TAIL_N;
        is_tail = 1;
    } else {
        return 0;
    }
    nb = n / 2;
    pb = (spx_word16_t *)malloc((size_t)n * sizeof(spx_word16_t));
    xb = (qref_sample_t *)malloc((size_t)n * sizeof(qref_sample_t));
    plo = (spx_word16_t *)malloc((size_t)nb * sizeof(spx_word16_t));
    phi = (spx_word16_t *)malloc((size_t)nb * sizeof(spx_word16_t));
    rlo = (qref_sample_t *)malloc((size_t)nb * sizeof(qref_sample_t));
    rhi = (qref_sample_t *)malloc((size_t)nb * sizeof(qref_sample_t));
    if (!pb || !xb || !plo || !phi || !rlo || !rhi) {
        free(pb); free(xb); free(plo); free(phi); free(rlo); free(rhi);
        return 1;
    }
    if (is_tail) {
        memset(pb, 0, (size_t)n * sizeof(spx_word16_t));
        memset(xb, 0, (size_t)n * sizeof(qref_sample_t));
    } else {
        for (k = 0; k < n; ++k) {
            int16_t v = a->x[a->pos + k];
            pb[k] = (spx_word16_t)v;
            xb[k] = (qref_sample_t)v;
        }
    }
    m = a->mem + QMF_C_GUARD;
    qmf_decomp(pb, qmf_h0_prod, plo, phi, n, QMF_REF_ORDER, m, NULL);
    qref_analysis_process(a->ref, xb, n, rlo, rhi);

    snprintf(layer, sizeof(layer), "analysis-chunk-low family=%d block=%d%s",
             a->family, a->blocks, is_tail ? "-tail" : "");
    if (qc_compare_ref_spx(layer, seq, rlo, plo, nb)) goto fail;
    snprintf(layer, sizeof(layer), "analysis-chunk-high family=%d block=%d%s",
             a->family, a->blocks, is_tail ? "-tail" : "");
    if (qc_compare_ref_spx(layer, seq, rhi, phi, nb)) goto fail;

    if (!is_tail) {
        /* Chunked production must reproduce the single long call sample by
         * sample, including the carried history at every boundary. */
        snprintf(layer, sizeof(layer), "analysis-chunk-vs-long-low family=%d block=%d",
                 a->family, a->blocks);
        if (qc_compare_spx_spx(layer, seq, a->long_lo + a->kpos, plo, nb)) goto fail;
        snprintf(layer, sizeof(layer), "analysis-chunk-vs-long-high family=%d block=%d",
                 a->family, a->blocks);
        if (qc_compare_spx_spx(layer, seq, a->long_hi + a->kpos, phi, nb)) goto fail;
    }

    /* Real memory: outer canaries, the unused mem[63] slot and the exact
     * history layout the next call will read, all checked. */
    if (!qc_guard_ok(a->mem) || m[QMF_REF_ORDER - 1] != 0)
        ++a->guard_bad;
    qref_analysis_mem(a->ref, rmem);
    snprintf(layer, sizeof(layer), "analysis-history family=%d block=%d",
             a->family, a->blocks);
    if (qc_compare_ref_spx(layer, seq, rmem, m, QMF_REF_ORDER - 1)) goto fail;

    if (is_tail && a->tail == QMF_C_TAIL_BLOCKS - 1) {
        int tail_dirty = 0;
        for (k = 0; k < nb; ++k) {
#ifdef FIXED_POINT
            if (plo[k] != 0 || phi[k] != 0) tail_dirty = 1;
#else
            if (fabs((double)plo[k]) > 1.0e-4 || fabs((double)phi[k]) > 1.0e-4)
                tail_dirty = 1;
#endif
        }
        for (g = 0; g < QMF_REF_ORDER - 1; ++g) {
#ifdef FIXED_POINT
            if (m[g] != 0) tail_dirty = 1;
#else
            if (fabs((double)m[g]) > 1.0e-4) tail_dirty = 1;
#endif
        }
        if (tail_dirty) {
            qc_report_mismatch("analysis-tail-flush", seq, 0.0,
                               (double)(plo[0] + phi[0]));
            TASK_CHECK(0);
            goto fail;
        }
        a->tail_bad = 1; /* marker: flush completed cleanly */
    }

    if (is_tail)
        ++a->tail;
    else {
        a->pos += n;
        a->kpos += nb;
        ++a->block;
    }
    ++a->blocks;
    free(pb); free(xb); free(plo); free(phi); free(rlo); free(rhi);
    return 0;

fail:
    free(pb); free(xb); free(plo); free(phi); free(rlo); free(rhi);
    return 1;
}

static int case_analysis_block_contract(void)
{
    ana_inst inst[4];
    int f, round, total_blocks = 0;
    memset(inst, 0, sizeof(inst));

    for (f = 0; f < 4; ++f) {
        ana_inst *a = &inst[f];
        a->family = f;
        a->variant = f & 1;
        if (f & 1) { a->sched = SCHED_B; a->ns = SCHED_B_COUNT; }
        else       { a->sched = SCHED_A; a->ns = SCHED_A_COUNT; }
        a->total = 0;
        for (int j = 0; j < a->ns; ++j) a->total += a->sched[j];
        a->x = (int16_t *)malloc((size_t)a->total * sizeof(int16_t));
        a->long_lo = (spx_word16_t *)malloc((size_t)(a->total / 2) * sizeof(spx_word16_t));
        a->long_hi = (spx_word16_t *)malloc((size_t)(a->total / 2) * sizeof(spx_word16_t));
        a->ref = qref_analysis_create();
        qc_install_guards(a->mem);
        TASK_CHECK(a->x && a->long_lo && a->long_hi && a->ref);
        for (int i = 0; i < a->total; ++i)
            a->x[i] = (int16_t)qc_gen_wave(f, a->variant, i, a->total);
        if (ana_long_check(a))
            return 1;
    }

    /* Interleave the four history-distinct instances one block at a time;
     * each reference keeps its own absolute-time state. */
    round = 0;
    for (;;) {
        int active = 0;
        ++round;
        for (f = 0; f < 4; ++f) {
            ana_inst *a = &inst[f];
            if (a->block < a->ns || a->tail < QMF_C_TAIL_BLOCKS) {
                int rc = ana_step(a, total_blocks);
                ++total_blocks;
                if (rc) return 1;
                active = 1;
            }
        }
        if (!active) break;
        TASK_CHECK(round < 10000);
    }

    for (f = 0; f < 4; ++f) {
        TASK_CHECK(inst[f].blocks >= 24);
        TASK_CHECK(inst[f].guard_bad == 0);
        TASK_CHECK(inst[f].tail_bad == 1);
        TASK_CHECK(inst[f].block == inst[f].ns);
        TASK_CHECK(inst[f].tail == QMF_C_TAIL_BLOCKS);
        ana_destroy(&inst[f]);
    }
    TASK_CHECK(total_blocks >= 4 * 24);
    printf("ANALYSIS_BLOCK_CONTRACT instances=4 interleaved_blocks=%d "
           "schedules=A(%d)+B(%d) tail_blocks=%d per instance config=%s\n",
           total_blocks, SCHED_A_COUNT, SCHED_B_COUNT, QMF_C_TAIL_BLOCKS, QREF_CONFIG_NAME);
    return 0;
}

/* Targeted edge vectors: rounding midpoint, positive/negative odd samples
 * and final saturation, plus the 32-bit accumulator non-overflow proof for
 * the aligned worst-case vectors. */
static int case_analysis_edge_vectors(void)
{
    enum { N = 128, NB = N / 2 };
    int16_t x[N];
    spx_word16_t px[N];
    spx_word16_t py1[NB], py2[NB], mem[QMF_REF_ORDER];
    qref_sample_t xr[N], ry1[NB], ry2[NB];
    qref_analysis *r;
    int i;
    int64_t bound;

    /* Independent primitive definitions (same code in both config builds). */
    TASK_CHECK(qref_half_input(-1) == -1);
    TASK_CHECK(qref_half_input(-3) == -2);
    TASK_CHECK(qref_half_input(1) == 0);
    TASK_CHECK(qref_half_input(3) == 1);
    TASK_CHECK(qref_half_input(-32768) == -16384);
    TASK_CHECK(qref_round_shift15(16384) == 1);   /* positive midpoint rounds up */
    TASK_CHECK(qref_round_shift15(-16384) == 0);  /* negative midpoint bias */
    TASK_CHECK(qref_round_shift15(49152) == 2);
    TASK_CHECK(qref_round_shift15(-49152) == -1);
    TASK_CHECK(qref_saturate_qmf16(40000) == 32767);
    TASK_CHECK(qref_saturate_qmf16(-40000) == -32767);
    TASK_CHECK(qref_saturate_qmf16(-32768) == -32767); /* QMF clamp is +/-32767 */
    TASK_CHECK(qref_saturate_int16(-32768) == -32768);
    TASK_CHECK(qref_saturate_int16(40000) == 32767);

    /* (a) exact rounding midpoint on the low output k=0:
     * x[0]=16384 -> halved q=8192; h0[0]=2 -> raw=16384 -> rounded 1. */
    memset(x, 0, sizeof(x));
    x[0] = 16384;
    for (i = 0; i < N; ++i) {
        xr[i] = (qref_sample_t)x[i];
        px[i] = (spx_word16_t)x[i];
    }
    memset(mem, 0, sizeof(mem));
    qmf_decomp(px, qmf_h0_prod, py1, py2, N, QMF_REF_ORDER, mem, NULL);
    r = qref_analysis_create();
    qref_analysis_process(r, xr, N, ry1, ry2);
    qref_analysis_destroy(r);
    /* In the fixed build the production arrays are int16 and x is already
     * the right storage; in the float build qmf_decomp expects float, so
     * route through the reference-vs-production helper with converted prod. */
    if (qc_compare_ref_spx("analysis-edge-midpos-low", 101, ry1, py1, NB)) return 1;
    if (qc_compare_ref_spx("analysis-edge-midpos-high", 101, ry2, py2, NB)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry1[0] == 1 && ry2[0] == 1);
#endif

    /* (b) negative midpoint: x[0]=-16384 -> raw=-16384 -> biased shift 0. */
    memset(x, 0, sizeof(x));
    x[0] = -16384;
    for (i = 0; i < N; ++i) {
        xr[i] = (qref_sample_t)x[i];
        px[i] = (spx_word16_t)x[i];
    }
    memset(mem, 0, sizeof(mem));
    qmf_decomp(px, qmf_h0_prod, py1, py2, N, QMF_REF_ORDER, mem, NULL);
    r = qref_analysis_create();
    qref_analysis_process(r, xr, N, ry1, ry2);
    qref_analysis_destroy(r);
    if (qc_compare_ref_spx("analysis-edge-midneg-low", 102, ry1, py1, NB)) return 1;
    if (qc_compare_ref_spx("analysis-edge-midneg-high", 102, ry2, py2, NB)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry1[0] == 0 && ry2[0] == 0);
#endif

    /* (c) positive/negative ODD full-range sample through the centre taps:
     * k=16, m=32, h0[32]=30153.  +32767 halves to 16383 -> 15076;
     * -32767 arithmetically halves to -16384 -> -15076. */
    memset(x, 0, sizeof(x));
    x[0] = 32767;
    for (i = 0; i < N; ++i) {
        xr[i] = (qref_sample_t)x[i];
        px[i] = (spx_word16_t)x[i];
    }
    memset(mem, 0, sizeof(mem));
    qmf_decomp(px, qmf_h0_prod, py1, py2, N, QMF_REF_ORDER, mem, NULL);
    r = qref_analysis_create();
    qref_analysis_process(r, xr, N, ry1, ry2);
    qref_analysis_destroy(r);
    if (qc_compare_ref_spx("analysis-edge-oddpos-low", 103, ry1, py1, NB)) return 1;
    if (qc_compare_ref_spx("analysis-edge-oddpos-high", 103, ry2, py2, NB)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry1[16] == 15076 && ry2[16] == 15076);
#endif

    memset(x, 0, sizeof(x));
    x[0] = -32767;
    for (i = 0; i < N; ++i) {
        xr[i] = (qref_sample_t)x[i];
        px[i] = (spx_word16_t)x[i];
    }
    memset(mem, 0, sizeof(mem));
    qmf_decomp(px, qmf_h0_prod, py1, py2, N, QMF_REF_ORDER, mem, NULL);
    r = qref_analysis_create();
    qref_analysis_process(r, xr, N, ry1, ry2);
    qref_analysis_destroy(r);
    if (qc_compare_ref_spx("analysis-edge-oddneg-low", 104, ry1, py1, NB)) return 1;
    if (qc_compare_ref_spx("analysis-edge-oddneg-high", 104, ry2, py2, NB)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry1[16] == -15076 && ry2[16] == -15076);
#endif

    /* (d) final saturation, low path: align every tap of output k=32 with
     * the coefficient signs using x[r+1] = sign(h0[r])*32766 (halves to
     * +/-16383).  The exact 32-bit accumulator L1 bound is
     * 16383 * sum|h0| = 2,128,184,466 < INT32_MAX; the biased add stays
     * below 2,147,483,647 as well, so the production int32 accumulator
     * cannot overflow for this constructed input. */
    memset(x, 0, sizeof(x));
    bound = 0;
    for (i = 0; i < QMF_REF_ORDER; ++i) {
        int32_t c = qmf_ref_h0_q16[i];
        x[i + 1] = (c >= 0) ? 32766 : -32766;
        bound += (int64_t)(c < 0 ? -c : c) * 16383;
    }
    TASK_CHECK(bound <= 2147483647LL);
    TASK_CHECK(bound + 16384 <= 2147483647LL);
    printf("QMF_OVERFLOW_PROOF analysis-sat-low accumulator_l1=%lld limit=2147483647\n",
           (long long)bound);
    for (i = 0; i < N; ++i) {
        xr[i] = (qref_sample_t)x[i];
        px[i] = (spx_word16_t)x[i];
    }
    memset(mem, 0, sizeof(mem));
    qmf_decomp(px, qmf_h0_prod, py1, py2, N, QMF_REF_ORDER, mem, NULL);
    r = qref_analysis_create();
    qref_analysis_process(r, xr, N, ry1, ry2);
    qref_analysis_destroy(r);
    if (qc_compare_ref_spx("analysis-edge-satlow-low", 105, ry1, py1, NB)) return 1;
    if (qc_compare_ref_spx("analysis-edge-satlow-high", 105, ry2, py2, NB)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry1[32] == 32767);
#else
    TASK_CHECK(fabs((double)ry1[32]) > 60000.0);
#endif

    /* (e) final saturation, mirror-high path: align with the high net
     * sign s[r]=(-1)^(r+1) (even r negates h0, odd r keeps it). */
    memset(x, 0, sizeof(x));
    for (i = 0; i < QMF_REF_ORDER; ++i) {
        int32_t c = qmf_ref_h0_q16[i];
        int high_sign = (i & 1) ? 1 : -1;
        int align = high_sign * ((c >= 0) ? 1 : -1);
        x[i + 1] = (int16_t)(align * 32766);
    }
    for (i = 0; i < N; ++i) {
        xr[i] = (qref_sample_t)x[i];
        px[i] = (spx_word16_t)x[i];
    }
    memset(mem, 0, sizeof(mem));
    qmf_decomp(px, qmf_h0_prod, py1, py2, N, QMF_REF_ORDER, mem, NULL);
    r = qref_analysis_create();
    qref_analysis_process(r, xr, N, ry1, ry2);
    qref_analysis_destroy(r);
    if (qc_compare_ref_spx("analysis-edge-sathigh-low", 106, ry1, py1, NB)) return 1;
    if (qc_compare_ref_spx("analysis-edge-sathigh-high", 106, ry2, py2, NB)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry2[32] == 32767);
#else
    TASK_CHECK(fabs((double)ry2[32]) > 60000.0);
#endif

    printf("ANALYSIS_EDGE_VECTORS midpoint=yes odd_pm=yes saturation=yes "
           "overflow_proof=yes config=%s\n", QREF_CONFIG_NAME);
    return 0;
}

/* ================================================================== */
/* Group: synthesis                                                    */
/* ================================================================== */

typedef struct {
    int mode;
    const int *sched;
    int ns;
    int total_n;
    int nb_total;
    int16_t *b1;
    int16_t *b2;
    spx_word16_t *long_y;
    qref_synthesis *ref;
    spx_word16_t m1[QMF_REF_ORDER + 2 * QMF_C_GUARD];
    spx_word16_t m2[QMF_REF_ORDER + 2 * QMF_C_GUARD];
    int block;
    int bpos;
    int opos;
    int tail;
    int blocks;
    int guard_bad;
    int tail_bad;
} syn_inst;

static void syn_destroy(syn_inst *s)
{
    if (!s) return;
    free(s->b1);
    free(s->b2);
    free(s->long_y);
    qref_synthesis_destroy(s->ref);
}

/* Build the two independent band sequences for a synthesis mode. */
static int syn_fill_bands(syn_inst *s)
{
    int k;
    s->b1 = (int16_t *)calloc((size_t)s->nb_total, sizeof(int16_t));
    s->b2 = (int16_t *)calloc((size_t)s->nb_total, sizeof(int16_t));
    TASK_CHECK(s->b1 && s->b2);
    for (k = 0; k < s->nb_total; ++k) {
        switch (s->mode) {
        case 0: /* low-only pulse */
            s->b1[k] = (int16_t)qc_gen_wave(0, 0, k, s->nb_total);
            break;
        case 1: /* high-only pulse (different phase) */
            s->b2[k] = (int16_t)qc_gen_wave(0, 3, k, s->nb_total);
            break;
        case 2: /* low-only alternating */
            s->b1[k] = (int16_t)qc_gen_wave(1, 0, k, s->nb_total);
            break;
        case 3: /* high-only alternating (phase flipped) */
            s->b2[k] = (int16_t)qc_gen_wave(1, 1, k, s->nb_total);
            break;
        case 4: /* two DIFFERENT dual-tone sequences */
            s->b1[k] = (int16_t)qc_gen_wave(2, 0, k, s->nb_total);
            s->b2[k] = (int16_t)qc_gen_wave(2, 1, k, s->nb_total);
            break;
        default: /* mode 5: two different silence-tail sequences */
            s->b1[k] = (int16_t)qc_gen_wave(3, 0, k, s->nb_total);
            s->b2[k] = (int16_t)qc_gen_wave(3, 1, k, s->nb_total);
            break;
        }
    }
    return 0;
}

static int syn_long_check(syn_inst *s)
{
    int i;
    spx_word16_t *p1 = (spx_word16_t *)malloc((size_t)s->nb_total * sizeof(spx_word16_t));
    spx_word16_t *p2 = (spx_word16_t *)malloc((size_t)s->nb_total * sizeof(spx_word16_t));
    qref_sample_t *q1 = (qref_sample_t *)malloc((size_t)s->nb_total * sizeof(qref_sample_t));
    qref_sample_t *q2 = (qref_sample_t *)malloc((size_t)s->nb_total * sizeof(qref_sample_t));
    qref_sample_t *ry = (qref_sample_t *)malloc((size_t)s->total_n * sizeof(qref_sample_t));
    spx_word16_t lm1[QMF_REF_ORDER], lm2[QMF_REF_ORDER];
    qref_synthesis *rl;
    char layer[96];
    int rc = 0;
    if (!p1 || !p2 || !q1 || !q2 || !ry) {
        free(p1); free(p2); free(q1); free(q2); free(ry);
        return 1;
    }
    for (i = 0; i < s->nb_total; ++i) {
        p1[i] = (spx_word16_t)s->b1[i]; p2[i] = (spx_word16_t)s->b2[i];
        q1[i] = (qref_sample_t)s->b1[i]; q2[i] = (qref_sample_t)s->b2[i];
    }
    memset(lm1, 0, sizeof(lm1));
    memset(lm2, 0, sizeof(lm2));
    qmf_synth(p1, p2, qmf_h0_prod, s->long_y, s->total_n,
              QMF_REF_ORDER, lm1, lm2, NULL);
    rl = qref_synthesis_create();
    qref_synthesis_process(rl, q1, q2, s->total_n, ry);
    qref_synthesis_destroy(rl);
    snprintf(layer, sizeof(layer), "synthesis-long mode=%d", s->mode);
    if (qc_compare_ref_spx(layer, -1, ry, s->long_y, s->total_n)) rc = 1;
    free(p1); free(p2); free(q1); free(q2); free(ry);
    return rc;
}

static int syn_step(syn_inst *s, int seq)
{
    int n, hb, is_tail, k, i;
    spx_word16_t *p1, *p2, *py, *m1, *m2;
    qref_sample_t *q1, *q2, *ry, rm1[QMF_REF_ORDER], rm2[QMF_REF_ORDER];
    char layer[96];

    if (s->block < s->ns) {
        n = s->sched[s->block];
        is_tail = 0;
    } else if (s->tail < QMF_C_TAIL_BLOCKS) {
        n = QMF_C_TAIL_N;
        is_tail = 1;
    } else {
        return 0;
    }
    hb = n / 2;
    p1 = (spx_word16_t *)malloc((size_t)hb * sizeof(spx_word16_t));
    p2 = (spx_word16_t *)malloc((size_t)hb * sizeof(spx_word16_t));
    py = (spx_word16_t *)malloc((size_t)n * sizeof(spx_word16_t));
    q1 = (qref_sample_t *)malloc((size_t)hb * sizeof(qref_sample_t));
    q2 = (qref_sample_t *)malloc((size_t)hb * sizeof(qref_sample_t));
    ry = (qref_sample_t *)malloc((size_t)n * sizeof(qref_sample_t));
    if (!p1 || !p2 || !py || !q1 || !q2 || !ry) {
        free(p1); free(p2); free(py); free(q1); free(q2); free(ry);
        return 1;
    }
    if (is_tail) {
        memset(p1, 0, (size_t)hb * sizeof(spx_word16_t));
        memset(p2, 0, (size_t)hb * sizeof(spx_word16_t));
        memset(q1, 0, (size_t)hb * sizeof(qref_sample_t));
        memset(q2, 0, (size_t)hb * sizeof(qref_sample_t));
    } else {
        for (k = 0; k < hb; ++k) {
            int16_t v1 = s->b1[s->bpos + k];
            int16_t v2 = s->b2[s->bpos + k];
            p1[k] = (spx_word16_t)v1; p2[k] = (spx_word16_t)v2;
            q1[k] = (qref_sample_t)v1; q2[k] = (qref_sample_t)v2;
        }
    }
    m1 = s->m1 + QMF_C_GUARD;
    m2 = s->m2 + QMF_C_GUARD;
    qmf_synth(p1, p2, qmf_h0_prod, py, n, QMF_REF_ORDER, m1, m2, NULL);
    qref_synthesis_process(s->ref, q1, q2, n, ry);

    snprintf(layer, sizeof(layer), "synthesis-chunk mode=%d block=%d%s",
             s->mode, s->blocks, is_tail ? "-tail" : "");
    if (qc_compare_ref_spx(layer, seq, ry, py, n)) goto fail;

    if (!is_tail) {
        snprintf(layer, sizeof(layer), "synthesis-chunk-vs-long mode=%d block=%d",
                 s->mode, s->blocks);
        if (qc_compare_spx_spx(layer, seq, s->long_y + s->opos, py, n)) goto fail;
    }

    /* Guard zones plus the unused even mem slots; the odd slots are the
     * exact history the next qmf_synth call reads. */
    if (!qc_guard_ok(s->m1) || !qc_guard_ok(s->m2))
        ++s->guard_bad;
    for (i = 0; i < QMF_REF_HALF; ++i) {
        if (m1[2 * i] != 0 || m2[2 * i] != 0)
            ++s->guard_bad;
    }
    qref_synthesis_mem(s->ref, rm1, rm2);
    snprintf(layer, sizeof(layer), "synthesis-history1 mode=%d block=%d",
             s->mode, s->blocks);
    if (qc_compare_ref_spx(layer, seq, rm1, m1, QMF_REF_ORDER)) goto fail;
    snprintf(layer, sizeof(layer), "synthesis-history2 mode=%d block=%d",
             s->mode, s->blocks);
    if (qc_compare_ref_spx(layer, seq, rm2, m2, QMF_REF_ORDER)) goto fail;

    if (is_tail && s->tail == QMF_C_TAIL_BLOCKS - 1) {
        int tail_dirty = 0;
        for (k = 0; k < n; ++k) {
#ifdef FIXED_POINT
            if (py[k] != 0) tail_dirty = 1;
#else
            if (fabs((double)py[k]) > 1.0e-4) tail_dirty = 1;
#endif
        }
        for (i = 0; i < QMF_REF_HALF; ++i) {
#ifdef FIXED_POINT
            if (m1[2 * i + 1] != 0 || m2[2 * i + 1] != 0) tail_dirty = 1;
#else
            if (fabs((double)m1[2 * i + 1]) > 1.0e-4 ||
                fabs((double)m2[2 * i + 1]) > 1.0e-4) tail_dirty = 1;
#endif
        }
        if (tail_dirty) {
            qc_report_mismatch("synthesis-tail-flush", seq, 0.0, (double)py[0]);
            TASK_CHECK(0);
            goto fail;
        }
        s->tail_bad = 1;
    }

    if (is_tail)
        ++s->tail;
    else {
        s->bpos += hb;
        s->opos += n;
        ++s->block;
    }
    ++s->blocks;
    free(p1); free(p2); free(py); free(q1); free(q2); free(ry);
    return 0;

fail:
    free(p1); free(p2); free(py); free(q1); free(q2); free(ry);
    return 1;
}

static int case_synthesis_block_contract(void)
{
    syn_inst inst[6];
    int m, round, total_blocks = 0;
    memset(inst, 0, sizeof(inst));

    for (m = 0; m < 6; ++m) {
        syn_inst *s = &inst[m];
        s->mode = m;
        if (m & 1) { s->sched = SCHED_B; s->ns = SCHED_B_COUNT; }
        else       { s->sched = SCHED_A; s->ns = SCHED_A_COUNT; }
        s->total_n = 0;
        for (int j = 0; j < s->ns; ++j) s->total_n += s->sched[j];
        s->nb_total = s->total_n / 2;
        s->long_y = (spx_word16_t *)malloc((size_t)s->total_n * sizeof(spx_word16_t));
        s->ref = qref_synthesis_create();
        qc_install_guards(s->m1);
        qc_install_guards(s->m2);
        TASK_CHECK(s->long_y && s->ref);
        if (syn_fill_bands(s))
            return 1;
        if (syn_long_check(s))
            return 1;
    }

    /* Six history-distinct instances (low-only, high-only and two
     * different-band cases) interleaved block by block. */
    round = 0;
    for (;;) {
        int active = 0;
        ++round;
        for (m = 0; m < 6; ++m) {
            syn_inst *s = &inst[m];
            if (s->block < s->ns || s->tail < QMF_C_TAIL_BLOCKS) {
                int rc = syn_step(s, total_blocks);
                ++total_blocks;
                if (rc) return 1;
                active = 1;
            }
        }
        if (!active) break;
        TASK_CHECK(round < 10000);
    }

    for (m = 0; m < 6; ++m) {
        TASK_CHECK(inst[m].blocks >= 24);
        TASK_CHECK(inst[m].guard_bad == 0);
        TASK_CHECK(inst[m].tail_bad == 1);
        TASK_CHECK(inst[m].block == inst[m].ns);
        TASK_CHECK(inst[m].tail == QMF_C_TAIL_BLOCKS);
        syn_destroy(&inst[m]);
    }
    TASK_CHECK(total_blocks >= 6 * 24);
    printf("SYNTHESIS_BLOCK_CONTRACT instances=6 interleaved_blocks=%d "
           "modes=low-only/high-only/two-different tail_blocks=%d config=%s\n",
           total_blocks, QMF_C_TAIL_BLOCKS, QREF_CONFIG_NAME);
    return 0;
}

/* Targeted synthesis edge vectors: midpoint rounding, odd samples and
 * final saturation on both the low and mirror-high paths. */
static int case_synthesis_edge_vectors(void)
{
    enum { N = 256, HB = N / 2 };
    int16_t b1[HB], b2[HB];
    spx_word16_t pb1[HB], pb2[HB];
    spx_word16_t py[N], m1[QMF_REF_ORDER], m2[QMF_REF_ORDER];
    qref_sample_t q1[HB], q2[HB], ry[N];
    qref_synthesis *s;
    int k, j;
    int64_t bound;

    /* (a) synthesis-side rounding midpoint on output n=0 (only tap m=0 is
     * live): h0[0]=2, band x1[0]=8192 -> raw 16384 -> rounded 1. */
    memset(b1, 0, sizeof(b1));
    memset(b2, 0, sizeof(b2));
    b1[0] = 8192;
    for (k = 0; k < HB; ++k) {
        q1[k] = (qref_sample_t)b1[k];
        q2[k] = 0;
        pb1[k] = (spx_word16_t)b1[k];
        pb2[k] = (spx_word16_t)b2[k];
    }
    memset(m1, 0, sizeof(m1));
    memset(m2, 0, sizeof(m2));
    qmf_synth(pb1, pb2,
              qmf_h0_prod, py, N, QMF_REF_ORDER, m1, m2, NULL);
    s = qref_synthesis_create();
    qref_synthesis_process(s, q1, q2, N, ry);
    qref_synthesis_destroy(s);
    if (qc_compare_ref_spx("syn-edge-midpos", 201, ry, py, N)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry[0] == 1);
#endif

    b1[0] = -8192;
    for (k = 0; k < HB; ++k) {
        q1[k] = (qref_sample_t)b1[k];
        pb1[k] = (spx_word16_t)b1[k];
        pb2[k] = (spx_word16_t)b2[k];
    }
    memset(m1, 0, sizeof(m1));
    memset(m2, 0, sizeof(m2));
    qmf_synth(pb1, pb2,
              qmf_h0_prod, py, N, QMF_REF_ORDER, m1, m2, NULL);
    s = qref_synthesis_create();
    qref_synthesis_process(s, q1, q2, N, ry);
    qref_synthesis_destroy(s);
    if (qc_compare_ref_spx("syn-edge-midneg", 202, ry, py, N)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry[0] == 0);
#endif

    /* (b) positive/negative odd band impulse through tap m=0:
     * x1[0]=+32767 -> raw 2*32767=65534 -> biased shift gives 2;
     * x1[0]=-32767 -> -49150 after bias -> floor shift -2. */
    b1[0] = 32767;
    for (k = 0; k < HB; ++k) {
        q1[k] = (qref_sample_t)b1[k];
        pb1[k] = (spx_word16_t)b1[k];
        pb2[k] = (spx_word16_t)b2[k];
    }
    memset(m1, 0, sizeof(m1));
    memset(m2, 0, sizeof(m2));
    qmf_synth(pb1, pb2,
              qmf_h0_prod, py, N, QMF_REF_ORDER, m1, m2, NULL);
    s = qref_synthesis_create();
    qref_synthesis_process(s, q1, q2, N, ry);
    qref_synthesis_destroy(s);
    if (qc_compare_ref_spx("syn-edge-oddpos", 203, ry, py, N)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry[0] == 2);
#endif

    b1[0] = -32767;
    for (k = 0; k < HB; ++k) {
        q1[k] = (qref_sample_t)b1[k];
        pb1[k] = (spx_word16_t)b1[k];
        pb2[k] = (spx_word16_t)b2[k];
    }
    memset(m1, 0, sizeof(m1));
    memset(m2, 0, sizeof(m2));
    qmf_synth(pb1, pb2,
              qmf_h0_prod, py, N, QMF_REF_ORDER, m1, m2, NULL);
    s = qref_synthesis_create();
    qref_synthesis_process(s, q1, q2, N, ry);
    qref_synthesis_destroy(s);
    if (qc_compare_ref_spx("syn-edge-oddneg", 204, ry, py, N)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry[0] == -2);
#endif

    /* (c) final saturation of the low synthesis path at output j=128
     * (even): only even taps m=2q are live, mapping to band K=64-m/2.
     * Align x1[K] with sign(h0[m])*20000; L1 bound = 64951*20000 =
     * 1,299,020,000 < INT32_MAX. */
    memset(b1, 0, sizeof(b1));
    memset(b2, 0, sizeof(b2));
    bound = 0;
    for (j = 0; j < QMF_REF_HALF; ++j) {
        int m = 2 * j;
        int K = 64 - j;
        int32_t c = qmf_ref_h0_q16[m];
        b1[K] = (int16_t)((c >= 0) ? 20000 : -20000);
        bound += (int64_t)(c < 0 ? -c : c) * 20000;
    }
    TASK_CHECK(bound <= 2147483647LL);
    printf("QMF_OVERFLOW_PROOF synthesis-sat-low accumulator_l1=%lld limit=2147483647\n",
           (long long)bound);
    for (k = 0; k < HB; ++k) {
        q1[k] = (qref_sample_t)b1[k];
        q2[k] = 0;
        pb1[k] = (spx_word16_t)b1[k];
        pb2[k] = (spx_word16_t)b2[k];
    }
    memset(m1, 0, sizeof(m1));
    memset(m2, 0, sizeof(m2));
    qmf_synth(pb1, pb2,
              qmf_h0_prod, py, N, QMF_REF_ORDER, m1, m2, NULL);
    s = qref_synthesis_create();
    qref_synthesis_process(s, q1, q2, N, ry);
    qref_synthesis_destroy(s);
    if (qc_compare_ref_spx("syn-edge-satlow", 205, ry, py, N)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry[128] == 32767);
#else
    TASK_CHECK(fabs((double)ry[128]) > 30000.0);
#endif

    /* (d) final saturation of the high synthesis path: for even output the
     * integer high coefficient is -h0[m], so align x2[K] = -sign(h0[m])*20000. */
    memset(b1, 0, sizeof(b1));
    memset(b2, 0, sizeof(b2));
    for (j = 0; j < QMF_REF_HALF; ++j) {
        int m = 2 * j;
        int K = 64 - j;
        int32_t c = qmf_ref_h0_q16[m];
        b2[K] = (int16_t)(((c >= 0) ? -20000 : 20000));
    }
    for (k = 0; k < HB; ++k) {
        q1[k] = 0;
        q2[k] = (qref_sample_t)b2[k];
        pb1[k] = (spx_word16_t)b1[k];
        pb2[k] = (spx_word16_t)b2[k];
    }
    memset(m1, 0, sizeof(m1));
    memset(m2, 0, sizeof(m2));
    qmf_synth(pb1, pb2,
              qmf_h0_prod, py, N, QMF_REF_ORDER, m1, m2, NULL);
    s = qref_synthesis_create();
    qref_synthesis_process(s, q1, q2, N, ry);
    qref_synthesis_destroy(s);
    if (qc_compare_ref_spx("syn-edge-sathigh", 206, ry, py, N)) return 1;
#ifdef FIXED_POINT
    TASK_CHECK(ry[128] == 32767);
#else
    TASK_CHECK(fabs((double)ry[128]) > 30000.0);
#endif

    printf("SYNTHESIS_EDGE_VECTORS midpoint=yes odd_pm=yes saturation=yes "
           "overflow_proof=yes config=%s\n", QREF_CONFIG_NAME);
    return 0;
}

/* ================================================================== */
/* Group: frames (public codec + observation hooks + recursion)        */
/* ================================================================== */

static int case_frames_lookahead(void)
{
    const SpeexMode *mnb = speex_lib_get_mode(SPEEX_MODEID_NB);
    const SpeexMode *mwb = speex_lib_get_mode(SPEEX_MODEID_WB);
    const SpeexMode *muwb = speex_lib_get_mode(SPEEX_MODEID_UWB);
    void *ne = speex_encoder_init(mnb);
    void *nd = speex_decoder_init(mnb);
    void *we = speex_encoder_init(mwb);
    void *wd = speex_decoder_init(mwb);
    void *ue = speex_encoder_init(muwb);
    void *ud = speex_decoder_init(muwb);
    int nbe = 0, nbd = 0, wbe = 0, wbd = 0, ube = 0, ubd = 0;
    int qmf_delay = QMF_REF_ORDER - 1; /* 63-sample QMF group delay per stage */
    int exp_wbe, exp_ube, exp_wbd, exp_ubd;

    TASK_CHECK(ne && nd && we && wd && ue && ud);
    TASK_CHECK(speex_encoder_ctl(ne, SPEEX_GET_LOOKAHEAD, &nbe) == 0);
    TASK_CHECK(speex_decoder_ctl(nd, SPEEX_GET_LOOKAHEAD, &nbd) == 0);
    TASK_CHECK(speex_encoder_ctl(we, SPEEX_GET_LOOKAHEAD, &wbe) == 0);
    TASK_CHECK(speex_decoder_ctl(wd, SPEEX_GET_LOOKAHEAD, &wbd) == 0);
    TASK_CHECK(speex_encoder_ctl(ue, SPEEX_GET_LOOKAHEAD, &ube) == 0);
    TASK_CHECK(speex_decoder_ctl(ud, SPEEX_GET_LOOKAHEAD, &ubd) == 0);

    /* Innermost NB constants: encoder lookahead NB_WINDOW_SIZE-NB_FRAME_SIZE
     * = 200-160 = 40 (8 kHz axis); decoder NB_SUBFRAME_SIZE = 40. */
    TASK_CHECK(nbe == 40);
    TASK_CHECK(nbd == 40);

    /* Recursive relations as implemented by sb_celp.c:
     *   SB encoder LA = 2 * inner encoder LA + (QMF_ORDER-1)   (per QMF)
     *   SB decoder LA = 2 * inner decoder LA                  (no QMF term)
     * WB is one QMF stage over NB; UWB is an outer QMF over a WB stage. */
    exp_wbe = 2 * nbe + qmf_delay;
    exp_ube = 2 * exp_wbe + qmf_delay;
    exp_wbd = 2 * nbd;
    exp_ubd = 2 * exp_wbd;

    if (wbe != exp_wbe) {
        qc_report_mismatch("frames-lookahead-wb-encoder", -1, exp_wbe, wbe);
        TASK_CHECK(0);
    }
    if (ube != exp_ube) {
        qc_report_mismatch("frames-lookahead-uwb-encoder", -1, exp_ube, ube);
        TASK_CHECK(0);
    }
    if (wbd != exp_wbd) {
        qc_report_mismatch("frames-lookahead-wb-decoder", -1, exp_wbd, wbd);
        TASK_CHECK(0);
    }
    if (ubd != exp_ubd) {
        qc_report_mismatch("frames-lookahead-uwb-decoder", -1, exp_ubd, ubd);
        TASK_CHECK(0);
    }
    printf("FRAMES_LOOKAHEAD nb_enc=%d nb_dec=%d | wb_enc=%d(exp %d) wb_dec=%d(exp %d) "
           "| uwb_enc=%d(exp %d) uwb_dec=%d(exp %d) config=%s\n",
           nbe, nbd, wbe, exp_wbe, wbd, exp_wbd, ube, exp_ube, ubd, exp_ubd,
           QREF_CONFIG_NAME);

    speex_encoder_destroy(ne); speex_decoder_destroy(nd);
    speex_encoder_destroy(we); speex_decoder_destroy(wd);
    speex_encoder_destroy(ue); speex_decoder_destroy(ud);
    return 0;
}

#define FRAME_MAX_KEYS 16

struct frame_key {
    const void *inst;
    int layer;
    qref_synthesis *ref;
};

typedef struct {
    int n_records;
    int cnt_layer1;
    int cnt_layer2;
    int cnt_site[3];
    int chain_checks;
    int guard_bad;
    int dec_errors;
    int saw_wb_handle;
    int saw_uwb_outer;
    const void *wb_handle;
    const void *uwb_handle;
    const void *inner_inst;
} frame_stats;

/* Drain observer records produced by one public decode call.  Every record
 * is fed to the independent synthesis reference with its own per-instance /
 * per-layer state and compared to the captured post-call output.  For UWB
 * calls the inner (layer 1) reference output is advanced into a separate
 * outer-chain reference, so the UWB outer low band is built level by level
 * from reference outputs (each layer's own rounding/saturation included),
 * never merged into one convolution. */
static int drain_frame_records(size_t first, size_t last, int is_uwb_call,
                               struct frame_key *keys, int *nkeys,
                               qref_synthesis *chain_outer,
                               qref_sample_t *chain_low, int *have_inner,
                               frame_stats *st)
{
    size_t ri;
    for (ri = first; ri < last; ++ri) {
        const qmf_obs_record *r = qmf_obs_get(ri);
        qref_synthesis *ref = NULL;
        qref_sample_t exp[QMF_C_MAX_N];
        char layer[128];
        int ki;

        if (!r || r->n > QMF_C_MAX_N)
            return 1;
        for (ki = 0; ki < *nkeys; ++ki) {
            if (keys[ki].inst == r->inst && keys[ki].layer == r->layer) {
                ref = keys[ki].ref;
                break;
            }
        }
        if (!ref) {
            if (*nkeys >= FRAME_MAX_KEYS)
                return 1;
            ref = qref_synthesis_create();
            keys[*nkeys].inst = r->inst;
            keys[*nkeys].layer = r->layer;
            keys[*nkeys].ref = ref;
            ++*nkeys;
        }
        qref_synthesis_process(ref, r->x1, r->x2, r->n, exp);
        snprintf(layer, sizeof(layer),
                 "frames-qmf inst=%p layer=%d site=%d",
                 (const void *)r->inst, r->layer, r->site);
        if (qc_compare_q(layer, r->seq, exp, r->y, r->n))
            return 1;

        ++st->n_records;
        if (r->layer == QMF_OBS_LAYER_QMF16) ++st->cnt_layer1;
        if (r->layer == QMF_OBS_LAYER_QMF32) ++st->cnt_layer2;
        if (r->site >= 0 && r->site <= 2) ++st->cnt_site[r->site];
        if (r->inst == st->wb_handle) st->saw_wb_handle = 1;
        if (r->layer == QMF_OBS_LAYER_QMF32 && r->inst == st->uwb_handle)
            st->saw_uwb_outer = 1;

        if (is_uwb_call && r->layer == QMF_OBS_LAYER_QMF16) {
            memcpy(chain_low, exp, (size_t)r->n * sizeof(qref_sample_t));
            *have_inner = 1;
            if (!st->inner_inst)
                st->inner_inst = r->inst;
        }
        if (is_uwb_call && r->layer == QMF_OBS_LAYER_QMF32) {
            qref_sample_t cexp[QMF_C_MAX_N];
            if (!*have_inner) {
                qc_report_mismatch("frames-uwb-chain-missing-inner", r->seq, 0.0, 1.0);
                TASK_CHECK(0);
                return 1;
            }
            qref_synthesis_process(chain_outer, chain_low, r->x2, r->n, cexp);
            if (qc_compare_q("frames-uwb-outer-chain-from-inner-reference",
                             r->seq, cexp, r->y, r->n))
                return 1;
            ++st->chain_checks;
            *have_inner = 0;
        }
    }
    return 0;
}

static void frame_check_guards(spx_int16_t *outbuf, frame_stats *st)
{
    int g;
    for (g = 0; g < QMF_C_OUT_GUARD; ++g) {
        if (outbuf[g] != (spx_int16_t)0x5a5a ||
            outbuf[640 + QMF_C_OUT_GUARD + g] != (spx_int16_t)0x5a5a)
            ++st->guard_bad;
    }
}

static int case_frames_public_qmf_observation(void)
{
    const SpeexMode *mnb = speex_lib_get_mode(SPEEX_MODEID_NB);
    const SpeexMode *mwb = speex_lib_get_mode(SPEEX_MODEID_WB);
    const SpeexMode *muwb = speex_lib_get_mode(SPEEX_MODEID_UWB);
    void *nb_enc = speex_encoder_init(mnb);
    void *wb_enc = speex_encoder_init(mwb);
    void *wb_dec = speex_decoder_init(mwb);
    void *uwb_enc = speex_encoder_init(muwb);
    void *uwb_dec = speex_decoder_init(muwb);
    void *nb_enc_cross = speex_encoder_init(mnb);
    SpeexBits eb, rb, nbb;
    char bytes[4096];
    spx_int16_t outbuf[640 + 2 * QMF_C_OUT_GUARD];
    spx_int16_t *out = outbuf + QMF_C_OUT_GUARD;
    spx_int16_t in320[320], in640[640], in160[160];
    struct frame_key keys[FRAME_MAX_KEYS];
    int nkeys = 0;
    qref_synthesis *chain_outer = qref_synthesis_create();
    qref_sample_t chain_low[QMF_C_MAX_N];
    int have_inner = 0;
    frame_stats st;
    int q = 5, vbr = 0, dtx = 0;
    int gpos_wb = 0, gpos_uwb = 0, gpos_nb = 0;
    int f, g;
    int failed = 0;

    memset(&st, 0, sizeof(st));
    st.wb_handle = wb_dec;
    st.uwb_handle = uwb_dec;
    memset(keys, 0, sizeof(keys));
    memset(outbuf, 0, sizeof(outbuf));
    for (g = 0; g < QMF_C_OUT_GUARD; ++g) {
        outbuf[g] = (spx_int16_t)0x5a5a;
        outbuf[640 + QMF_C_OUT_GUARD + g] = (spx_int16_t)0x5a5a;
    }

    TASK_CHECK(nb_enc && wb_enc && wb_dec && uwb_enc && uwb_dec && nb_enc_cross);
    speex_bits_init(&eb);
    speex_bits_init(&rb);
    speex_bits_init(&nbb);
    TASK_CHECK(chain_outer);

    speex_encoder_ctl(wb_enc, SPEEX_SET_QUALITY, &q);
    speex_encoder_ctl(uwb_enc, SPEEX_SET_QUALITY, &q);
    speex_encoder_ctl(nb_enc, SPEEX_SET_QUALITY, &q);
    speex_encoder_ctl(nb_enc_cross, SPEEX_SET_QUALITY, &q);
    speex_encoder_ctl(wb_enc, SPEEX_SET_VBR, &vbr);
    speex_encoder_ctl(uwb_enc, SPEEX_SET_VBR, &vbr);
    speex_encoder_ctl(nb_enc_cross, SPEEX_SET_VBR, &vbr);
    speex_encoder_ctl(wb_enc, SPEEX_SET_DTX, &dtx);
    speex_encoder_ctl(uwb_enc, SPEEX_SET_DTX, &dtx);
    speex_encoder_ctl(nb_enc_cross, SPEEX_SET_DTX, &dtx);

    qmf_obs_reset();

    /* ---- WB: 18 frames with single loss (f=5), consecutive losses
     * (f=10,11) and recovery (f=6, f=12 normal after loss) ---- */
    for (f = 0; f < 18; ++f) {
        int i;
        size_t before;
        int dr, len;
        for (i = 0; i < 320; ++i)
            in320[i] = qc_frame_sample(gpos_wb + i, 0);
        gpos_wb += 320;
        speex_bits_reset(&eb);
        if (speex_encode_int(wb_enc, in320, &eb) < 0) { ++st.dec_errors; break; }
        len = speex_bits_write(&eb, bytes, (int)sizeof(bytes));
        TASK_CHECK(len > 0 && len < (int)sizeof(bytes));
        before = qmf_obs_count();
        if (f == 5 || f == 10 || f == 11)
            dr = speex_decode_int(wb_dec, NULL, out);
        else {
            speex_bits_read_from(&rb, bytes, len);
            dr = speex_decode_int(wb_dec, &rb, out);
        }
        if (dr != 0) ++st.dec_errors;
        frame_check_guards(outbuf, &st);
        if (drain_frame_records(before, qmf_obs_count(), 0, keys, &nkeys,
                               chain_outer, chain_low, &have_inner, &st)) {
            failed = 1;
            goto done;
        }
    }

    /* ---- UWB: 18 frames, same loss/recovery pattern, recursive two-level
     * QMF (inner WB QMF then outer UWB QMF) ---- */
    for (f = 0; f < 18; ++f) {
        int i;
        size_t before;
        int dr, len;
        for (i = 0; i < 640; ++i)
            in640[i] = qc_frame_sample(gpos_uwb + i, 1);
        gpos_uwb += 640;
        speex_bits_reset(&eb);
        if (speex_encode_int(uwb_enc, in640, &eb) < 0) { ++st.dec_errors; break; }
        len = speex_bits_write(&eb, bytes, (int)sizeof(bytes));
        TASK_CHECK(len > 0 && len < (int)sizeof(bytes));
        before = qmf_obs_count();
        if (f == 5 || f == 10 || f == 11)
            dr = speex_decode_int(uwb_dec, NULL, out);
        else {
            speex_bits_read_from(&rb, bytes, len);
            dr = speex_decode_int(uwb_dec, &rb, out);
        }
        if (dr != 0) ++st.dec_errors;
        frame_check_guards(outbuf, &st);
        if (drain_frame_records(before, qmf_obs_count(), 1, keys, &nkeys,
                               chain_outer, chain_low, &have_inner, &st)) {
            failed = 1;
            goto done;
        }
    }

    /* ---- Legal NB bitstream handed to WB and UWB decoders through the
     * public entry only (no high-level mode setup): the WB/UWB layer sees
     * the absent wideband flag and takes the null-high QMF path. ---- */
    for (f = 0; f < 6; ++f) {
        int i;
        size_t before;
        int dr;
        for (i = 0; i < 160; ++i)
            in160[i] = qc_frame_sample(gpos_nb + i, 2);
        gpos_nb += 160;
        speex_bits_reset(&nbb);
        if (speex_encode_int(nb_enc_cross, in160, &nbb) < 0) { ++st.dec_errors; break; }

        speex_bits_rewind(&nbb);
        before = qmf_obs_count();
        dr = speex_decode_int(wb_dec, &nbb, out);
        if (dr != 0) ++st.dec_errors;
        frame_check_guards(outbuf, &st);
        if (drain_frame_records(before, qmf_obs_count(), 0, keys, &nkeys,
                               chain_outer, chain_low, &have_inner, &st)) {
            failed = 1;
            goto done;
        }

        speex_bits_rewind(&nbb);
        before = qmf_obs_count();
        dr = speex_decode_int(uwb_dec, &nbb, out);
        if (dr != 0) ++st.dec_errors;
        frame_check_guards(outbuf, &st);
        if (drain_frame_records(before, qmf_obs_count(), 1, keys, &nkeys,
                               chain_outer, chain_low, &have_inner, &st)) {
            failed = 1;
            goto done;
        }
    }

    TASK_CHECK(st.dec_errors == 0);
    TASK_CHECK(st.guard_bad == 0);
    /* 18 WB + 18 UWB*2 + 6 NB->WB + 6 NB->UWB*2 = 72 QMF synth calls. */
    TASK_CHECK(st.n_records == 72);
    TASK_CHECK(st.cnt_layer1 == 48);
    TASK_CHECK(st.cnt_layer2 == 24);
    /* site0 PLC losses: 3 WB + 3 UWB outer + 3 UWB inner = 9.
     * site1 NB/null-high: 6 NB->WB + 6 NB->UWB outer + 6 inner = 18.
     * site2 regular: 15 WB + 15 UWB outer + 15 UWB inner = 45. */
    TASK_CHECK(st.cnt_site[QMF_OBS_SITE_LOST] == 9);
    TASK_CHECK(st.cnt_site[QMF_OBS_SITE_NULL] == 18);
    TASK_CHECK(st.cnt_site[QMF_OBS_SITE_NORMAL] == 45);
    TASK_CHECK(st.chain_checks == 24);
    TASK_CHECK(st.saw_wb_handle == 1);
    TASK_CHECK(st.saw_uwb_outer == 1);
    TASK_CHECK(st.inner_inst != NULL);
    TASK_CHECK(st.inner_inst != (const void *)wb_dec);
    TASK_CHECK(st.inner_inst != (const void *)uwb_dec);
    printf("FRAMES_PUBLIC_QMF_OBSERVATION wb_frames=18 uwb_frames=18 nb_cross=6 "
           "records=%d L1=%d L2=%d sites(lost/null/normal)=%d/%d/%d chain=%d "
           "distinct_inner_instance=yes guards_bad=%d config=%s\n",
           st.n_records, st.cnt_layer1, st.cnt_layer2,
           st.cnt_site[0], st.cnt_site[1], st.cnt_site[2], st.chain_checks,
           st.guard_bad, QREF_CONFIG_NAME);

done:
    speex_bits_destroy(&eb);
    speex_bits_destroy(&rb);
    speex_bits_destroy(&nbb);
    qref_synthesis_destroy(chain_outer);
    for (int ki = 0; ki < nkeys; ++ki)
        qref_synthesis_destroy(keys[ki].ref);
    speex_encoder_destroy(nb_enc);
    speex_encoder_destroy(wb_enc);
    speex_decoder_destroy(wb_dec);
    speex_encoder_destroy(uwb_enc);
    speex_decoder_destroy(uwb_dec);
    speex_encoder_destroy(nb_enc_cross);
    qmf_obs_reset();
    /* A content divergence is reported through TASK_CHECK(0) inside the
     * comparator; the drain path sets failed so the case returns nonzero
     * and the driver exits 4. */
    return failed ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Registration (consumed by task_support/driver.c via check.h)       */
/* ------------------------------------------------------------------ */
const struct task_case task_cases[] = {
    {"analysis", "coefficient_table",   case_analysis_coefficient_table},
    {"analysis", "block_contract",      case_analysis_block_contract},
    {"analysis", "edge_vectors",        case_analysis_edge_vectors},
    {"synthesis", "block_contract",     case_synthesis_block_contract},
    {"synthesis", "edge_vectors",      case_synthesis_edge_vectors},
    {"frames",    "lookahead_recursion", case_frames_lookahead},
    {"frames",    "public_qmf_observation", case_frames_public_qmf_observation},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
