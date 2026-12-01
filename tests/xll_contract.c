/*
 * Contract tests for the independent XLL integer reconstruction model and the
 * bitstream fixture.  Three groups are registered through task_cases:
 *
 *   predictors - adaptive/fixed prediction, Q16 rounding, 23-bit clipping
 *   ordering   - decorrelation, original-order mapping and LSB ownership
 *   bitstream  - full frames parsed by xll_parse and the production filters
 *
 * Expectations are derived solely from the independent model and hand
 * arithmetic; production reconstruction results are never used as the oracle.
 */

#include "task_support/check.h"

#include "xll_model.h"
#include "libdcadec/common.h"
#include "libdcadec/exss_parser.h"
#include "libdcadec/xll_decoder.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

#define NS_MAX      XMD_MAX_SAMPLES
#define FRAME_BYTES 1024

static int expect_ll(long long got, long long want, const char *what,
                     const char *inst, int frame, int seg, int ch, int sample)
{
    struct xmd_ctx ctx = { inst, frame, seg, ch, sample };
    return xmd_expect(got, want, what, &ctx);
}

#define CK(got, want, what, inst, frame, seg, ch, sample) \
    TASK_CHECK(expect_ll((long long)(got), (long long)(want), what, \
                         inst, frame, seg, ch, sample))

static void fill_predictor(struct xmd_predictor *p, int adapt, int fixed,
                           const int *refl, int nrefl)
{
    p->adapt_order = adapt;
    p->fixed_order = adapt ? 0 : fixed;
    for (int i = 0; i < XMD_MAX_ORDER; i++)
        p->refl_index[i] = i < nrefl ? refl[i] : 0;
}

static void zero_lsb(struct xmd_frame_cfg *cfg)
{
    for (int i = 0; i < XMD_MAX_CH; i++) {
        cfg->lsb[i].nscalablelsbs = 0;
        cfg->lsb[i].bit_width_adjust = 0;
    }
    cfg->fixed_lsb_width = 0;
}

static void identity_order(struct xmd_frame_cfg *cfg)
{
    cfg->decor_enabled = 0;
    for (int i = 0; i < XMD_MAX_CH; i++) {
        cfg->orig_order[i] = i;
        cfg->decor_coeff[i / 2] = 0;
    }
}

static void init_cfg(struct xmd_frame_cfg *cfg, int nch, int ns, int bits)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->nchannels = nch;
    cfg->nsamples = ns;
    cfg->pcm_bits = bits;
    cfg->storage_bits = bits;
    identity_order(cfg);
    zero_lsb(cfg);
}

/* Build a legal low-bit contribution (L << adj).  When scalable LSBs and
 * bit_width_adjust overlap, only shift-adj bits of L stay inside the low
 * section, so the pattern is masked to the effective width. */
static int legal_low_bits(int pattern, int nscalablelsbs, int shift, int adj)
{
    if (!nscalablelsbs)
        return 0;
    int eff_bits = nscalablelsbs;
    if (shift - adj < eff_bits)
        eff_bits = shift - adj;
    if (eff_bits <= 0)
        return 0;
    int lval = pattern & ((1 << eff_bits) - 1);
    return lval << adj;
}

/* The L value that the model split must recover for the same pattern. */
static int legal_lsb_value(int pattern, int nscalablelsbs, int shift, int adj)
{
    if (!nscalablelsbs)
        return 0;
    int eff_bits = nscalablelsbs;
    if (shift - adj < eff_bits)
        eff_bits = shift - adj;
    if (eff_bits <= 0)
        return 0;
    return pattern & ((1 << eff_bits) - 1);
}

/* Independent hand rounding used only inside the assertions: explicit
 * quotient and remainder, never the production norm helpers. */
static int hand_round16(int64_t a)
{
    int64_t num = a + 32768;
    int64_t q = num / 65536;
    int64_t r = num % 65536;
    if (r != 0 && num < 0)
        q--;
    return (int)q;
}

static int hand_round3(int64_t a)
{
    int64_t num = a + 4;
    int64_t q = num / 8;
    int64_t r = num % 8;
    if (r != 0 && num < 0)
        q--;
    return (int)q;
}

/* ================================================================== */
/* Predictor group                                                     */
/* ================================================================== */

/* Adaptive prediction at orders 1, 2, 3, 8 and 15, with positive and
 * negative reflection coefficients and asymmetric starting samples. */
static int case_adapt_orders(void)
{
    static const int orders[5] = { 1, 2, 3, 8, 15 };
    /* Mixed sign indices; -128 is forbidden, stay well inside. */
    static const int refl_sets[5][15] = {
        { 5 },
        { -7, 11 },
        { 9, -13, 3 },
        { 2, -4, 6, -8, 10, -12, 14, -2 },
        { 1, -2, 3, -4, 5, -6, 7, -8, 9, -10, 11, -12, 13, -14, 15 }
    };
    int n = 16;

    for (int t = 0; t < 5; t++) {
        int order = orders[t];
        struct xmd_frame_cfg cfg;
        init_cfg(&cfg, 1, n, 16);
        fill_predictor(&cfg.pred[0], order, 0, refl_sets[t], order);

        /* Asymmetric starting values: negatives and positives, deliberately
         * not symmetric around zero. */
        for (int i = 0; i < n; i++)
            cfg.pcm[0][i] = (i - order) * 37 + (i % 3) * 11 - 5;

        struct xmd_frame_model m;
        TASK_CHECK(xmd_model_build(&cfg, &m) == 0);

        /* The first `order` samples are raw starting values. */
        for (int i = 0; i < order; i++)
            CK(m.resid[0][i], cfg.pcm[0][i], "adapt raw start", "adapt",
               0, 0, 0, i);

        /* Hand-expand the order-1 and order-2 direct coefficients. */
        if (order == 1) {
            int rc = xmd_reflection_coeff(refl_sets[0][0]);
            CK(m.direct_coeff[0][0], rc, "order1 direct coeff", "adapt",
               0, 0, 0, 0);
        } else if (order == 2) {
            int r0 = xmd_reflection_coeff(refl_sets[1][0]);
            int r1 = xmd_reflection_coeff(refl_sets[1][1]);
            int expect0 = r0 + xmd_mul_q16(r1, r0);
            int expect1 = r1;
            CK(m.direct_coeff[0][0], expect0, "order2 coeff0", "adapt",
               0, 0, 0, 0);
            CK(m.direct_coeff[0][1], expect1, "order2 coeff1", "adapt",
               0, 0, 0, 1);
        }

        /* Every later residual is target plus the independently hand-computed
         * prediction: the adaptive filter subtracts on reconstruction. */
        for (int j = 0; j < n - order; j++) {
            int64_t sum = 0;
            for (int k = 0; k < order; k++)
                sum += (int64_t)cfg.pcm[0][j + k] *
                       m.direct_coeff[0][order - 1 - k];
            int pred = xmd_clip23(hand_round16(sum));
            CK(m.resid[0][j + order], cfg.pcm[0][j + order] + pred,
               "adapt residual", "adapt", 0, 0, 0, j + order);
            /* The stored norm trace is the value before clipping. */
            CK(m.norm_before_clip[0][j + order], hand_round16(sum),
               "adapt norm trace", "adapt", 0, 0, 0, j + order);
        }

        /* Independent forward reconstruction from the residuals alone. */
        int out[NS_MAX];
        xmd_adapt_decode(m.resid[0], n, order, m.direct_coeff[0], out, NULL);
        for (int i = 0; i < n; i++)
            CK(out[i], cfg.pcm[0][i], "adapt decode", "adapt", 0, 0, 0, i);
    }
    return 0;
}

/* Fixed prediction at orders 0..3 over a step, alternating-sign and
 * nonlinear sequence, checked against hand-derived differences. */
static int case_fixed_orders(void)
{
    int n = 12;
    int seq[3][NS_MAX];
    for (int i = 0; i < n; i++) {
        seq[0][i] = (i >= 4) ? 100 : 10;                 /* step */
        seq[1][i] = (i & 1) ? -33 : 33;                  /* alternating */
        seq[2][i] = i * i - 3 * i + 7;                   /* nonlinear */
    }

    for (int s = 0; s < 3; s++) {
        for (int fixed = 0; fixed <= 3; fixed++) {
            struct xmd_frame_cfg cfg;
            init_cfg(&cfg, 1, n, 16);
            fill_predictor(&cfg.pred[0], 0, fixed, NULL, 0);
            for (int i = 0; i < n; i++)
                cfg.pcm[0][i] = seq[s][i];

            struct xmd_frame_model m;
            TASK_CHECK(xmd_model_build(&cfg, &m) == 0);

            /* Hand-derived residual: apply `fixed` first-difference passes. */
            int hand[NS_MAX];
            memcpy(hand, seq[s], sizeof(int) * (size_t)n);
            for (int pass = 0; pass < fixed; pass++)
                for (int i = n - 1; i > 0; i--)
                    hand[i] -= hand[i - 1];
            for (int i = 0; i < n; i++)
                CK(m.resid[0][i], hand[i], "fixed residual", "fixed",
                   0, 0, 0, i);

            int out[NS_MAX];
            xmd_fixed_decode(m.resid[0], n, fixed, out);
            for (int i = 0; i < n; i++)
                CK(out[i], seq[s][i], "fixed decode", "fixed", 0, 0, 0, i);
        }
    }
    return 0;
}

/* Hand-computable Q16 negative half-grid rounding: the intermediate value
 * stays integer; no floating point is introduced. */
static int case_q16_half_grid(void)
{
    struct { int a, b; } cases[] = {
        { 1, -32767 }, { -1, 32767 }, { 3, -32768 }, { -3, 32768 },
        { 1, 32767 }, { 1, 32768 }, { -5, -21845 }
    };
    for (unsigned t = 0; t < sizeof(cases) / sizeof(cases[0]); t++) {
        int64_t product = (int64_t)cases[t].a * cases[t].b;
        int got = xmd_mul_q16(cases[t].a, cases[t].b);
        int want = hand_round16(product);
        CK(got, want, "q16 round", "q16", 0, 0, 0, (int)t);

        /* Explicit quotient/remainder of the shifted numerator. */
        int64_t num = product + 32768;
        int64_t q = num / 65536;
        int64_t r = num % 65536;
        if (r != 0 && num < 0)
            q--;
        CK((long long)got, q, "q16 quotient", "q16", 0, 0, 0, (int)t);

        /* The first negative cases sit exactly on the half grid: the
         * numerator remainder is 1, not 0. */
        if (t < 2)
            CK(r, 1, "q16 half-grid remainder", "q16", 0, 0, 0, (int)t);
    }
    /* Direct half-grid values. */
    CK(xmd_mul_q16(1, -32767), 0, "neg half grid -> 0", "q16", 0, 0, 0, 0);
    /* (-1)*(-32767) = 32767: 32767 + 32768 = 65535, still below 65536. */
    CK(xmd_mul_q16(-1, -32767), 0, "positive sub-half -> 0", "q16",
       0, 0, 0, 1);
    CK(xmd_mul_q16(1, 32768), 1, "pos half grid -> 1", "q16", 0, 0, 0, 2);
    return 0;
}

/* 23-bit prediction limiter, exercised through the prediction entry point
 * with hand-computed integer sums on both sides of the saturation range. */
static int case_clip23_limit(void)
{
    /* Two same-sign maximum-magnitude histories and near-unity coefficients
     * produce a normed prediction well past the 23-bit signed range. */
    int history[2] = { 8388607, 8388607 };
    int coeff[2] = { 65535, 65535 };

    int normed = 0;
    int pred = xmd_adapt_predict_step(history, 2, coeff, &normed);
    int64_t sum = (int64_t)history[0] * coeff[1] +
                  (int64_t)history[1] * coeff[0];
    CK(normed, hand_round16(sum), "clip norm positive side", "clip",
       0, 0, 0, 0);
    TASK_CHECK(normed > XMD_CLIP23_MAX);
    CK(pred, XMD_CLIP23_MAX, "clip high", "clip", 0, 0, 0, 0);

    int history2[2] = { -8388608, -8388608 };
    normed = 0;
    pred = xmd_adapt_predict_step(history2, 2, coeff, &normed);
    sum = (int64_t)history2[0] * coeff[1] + (int64_t)history2[1] * coeff[0];
    CK(normed, hand_round16(sum), "clip norm negative side", "clip",
       0, 0, 0, 1);
    TASK_CHECK(normed < XMD_CLIP23_MIN);
    CK(pred, XMD_CLIP23_MIN, "clip low", "clip", 0, 0, 0, 1);

    /* A value inside the range passes through untouched. */
    int small_hist[1] = { 12345 };
    int small_coeff[1] = { 32768 };
    normed = 0;
    pred = xmd_adapt_predict_step(small_hist, 1, small_coeff, &normed);
    int64_t small_sum = (int64_t)12345 * 32768;
    CK(normed, hand_round16(small_sum), "no-clip norm", "clip", 0, 0, 0, 2);
    CK(pred, hand_round16(small_sum), "no-clip passthrough", "clip",
       0, 0, 0, 2);
    return 0;
}

/* ================================================================== */
/* Ordering group                                                      */
/* ================================================================== */

/* Three channels with a non-self-inverse 3-cycle, mixed-sign pair coefficient
 * and an odd unpaired tail channel. */
static int case_decor_3ch_cycle(void)
{
    int n = 10;
    struct xmd_frame_cfg cfg;
    init_cfg(&cfg, 3, n, 16);
    cfg.decor_enabled = 1;
    cfg.orig_order[0] = 1;
    cfg.orig_order[1] = 2;
    cfg.orig_order[2] = 0;      /* 3-cycle, applying it twice does not undo */
    cfg.decor_coeff[0] = -9;    /* single pair; slot 2 stays unpaired */

    fill_predictor(&cfg.pred[0], 0, 0, NULL, 0);
    fill_predictor(&cfg.pred[1], 0, 0, NULL, 0);
    fill_predictor(&cfg.pred[2], 0, 0, NULL, 0);

    int base[3][NS_MAX];
    for (int i = 0; i < n; i++) {
        cfg.pcm[0][i] = 100 + i;
        cfg.pcm[1][i] = -200 + 2 * i;
        cfg.pcm[2][i] = 7 - 3 * i;
        for (int ch = 0; ch < 3; ch++)
            base[ch][i] = cfg.pcm[ch][i];
    }

    struct xmd_frame_model m;
    TASK_CHECK(xmd_model_build(&cfg, &m) == 0);

    /* Coding slot i carries original channel orig_order[i].  Only the pair
     * source (slot 0) and the unpaired tail (slot 2) survive encoding
     * untouched; the pair destination is covered by the hand check below. */
    for (int s = 0; s < n; s++) {
        CK(m.msb_coding[0][s], base[cfg.orig_order[0]][s],
           "coding slot mapping src", "decor3", 0, 0, 0, s);
        CK(m.msb_coding[2][s], base[cfg.orig_order[2]][s],
           "coding slot mapping unpaired", "decor3", 0, 0, 2, s);
    }

    /* Hand check of the single decorrelation pair, rounding kept separate. */
    for (int s = 0; s < n; s++) {
        int src = base[1][s];                    /* slot 0 source */
        int dst_before = base[2][s];             /* slot 1 before encode */
        CK(m.msb_coding[0][s], src, "pair src untouched", "decor3",
           0, 0, 0, s);
        CK(m.msb_coding[1][s],
           dst_before - hand_round3((int64_t)src * -9),
           "pair dst encoded", "decor3", 0, 0, 1, s);
        CK(m.msb_coding[2][s], base[0][s], "unpaired passthrough",
           "decor3", 0, 0, 2, s);
    }

    /* Reorder-before-decorrelation would give different planes. */
    int wrong[XMD_MAX_CH][XMD_MAX_SAMPLES];
    for (int i = 0; i < 3; i++)
        memcpy(wrong[i], base[i], sizeof(int) * (size_t)n);
    /* Deliberately wrong order: reorder first, then decorate. */
    int tmp[XMD_MAX_CH][XMD_MAX_SAMPLES];
    for (int i = 0; i < 3; i++)
        memcpy(tmp[cfg.orig_order[i]], wrong[i], sizeof(int) * (size_t)n);
    for (int s = 0; s < n; s++)
        tmp[1][s] -= hand_round3((int64_t)tmp[0][s] * -9);
    int differs = 0;
    for (int i = 0; i < 3; i++)
        for (int s = 0; s < n; s++)
            if (tmp[i][s] != m.msb_coding[i][s])
                differs = 1;
    TASK_CHECK(differs);
    return 0;
}

/* Four channels, two pairs with opposite-sign coefficients and a
 * non-self-inverse permutation. */
static int case_decor_4ch(void)
{
    int n = 8;
    struct xmd_frame_cfg cfg;
    init_cfg(&cfg, 4, n, 24);
    cfg.decor_enabled = 1;
    cfg.orig_order[0] = 2;
    cfg.orig_order[1] = 3;
    cfg.orig_order[2] = 0;
    cfg.orig_order[3] = 1;      /* swap of pairs: inverse is a different map */
    cfg.decor_coeff[0] = 12;
    cfg.decor_coeff[1] = -7;
    for (int i = 0; i < 4; i++)
        fill_predictor(&cfg.pred[i], 0, 0, NULL, 0);

    for (int ch = 0; ch < 4; ch++)
        for (int i = 0; i < n; i++)
            cfg.pcm[ch][i] = (ch + 1) * 1000 + (i - 3) * (ch - 2) * 17;

    struct xmd_frame_model m;
    TASK_CHECK(xmd_model_build(&cfg, &m) == 0);

    for (int pair = 0; pair < 2; pair++) {
        int c = cfg.decor_coeff[pair];
        int src_slot = pair * 2;
        int dst_slot = pair * 2 + 1;
        for (int s = 0; s < n; s++) {
            int src = cfg.pcm[cfg.orig_order[src_slot]][s];
            int dst = cfg.pcm[cfg.orig_order[dst_slot]][s];
            CK(m.msb_coding[src_slot][s], src, "4ch pair src", "decor4",
               0, 0, src_slot, s);
            CK(m.msb_coding[dst_slot][s],
               dst - hand_round3((int64_t)src * c), "4ch pair dst",
               "decor4", 0, 0, dst_slot, s);
        }
    }
    return 0;
}

/* LSB ownership: scalable LSBs, bit_width_adjust overlap and fixed_lsb_width
 * priority, including a channel that carries no LSB data but still shifts. */
static int case_lsb_ownership(void)
{
    int n = 8;
    struct xmd_frame_cfg cfg;
    init_cfg(&cfg, 4, n, 24);
    cfg.decor_enabled = 1;
    cfg.orig_order[0] = 1;
    cfg.orig_order[1] = 2;
    cfg.orig_order[2] = 3;
    cfg.orig_order[3] = 0;
    cfg.decor_coeff[0] = 5;
    cfg.decor_coeff[1] = -6;
    for (int i = 0; i < 4; i++)
        fill_predictor(&cfg.pred[i], 0, 0, NULL, 0);

    /* Distinct low-bit patterns per original channel. */
    cfg.lsb[0].nscalablelsbs = 2; cfg.lsb[0].bit_width_adjust = 1;
    cfg.lsb[1].nscalablelsbs = 3; cfg.lsb[1].bit_width_adjust = 0;
    cfg.lsb[2].nscalablelsbs = 0; cfg.lsb[2].bit_width_adjust = 2;
    cfg.lsb[3].nscalablelsbs = 1; cfg.lsb[3].bit_width_adjust = 0;

    /* Explicit shift rule checks. */
    CK(xmd_lsb_shift(0, 2, 1), 2, "overlap shift", "lsb", 0, 0, 0, 0);
    CK(xmd_lsb_shift(0, 3, 0), 3, "plain scalable shift", "lsb", 0, 0, 1, 0);
    CK(xmd_lsb_shift(0, 0, 2), 2, "adjust-only shift", "lsb", 0, 0, 2, 0);
    CK(xmd_lsb_shift(4, 2, 1), 4, "fixed width priority", "lsb", 0, 0, 0, 1);

    for (int ch = 0; ch < 4; ch++) {
        int shift = xmd_lsb_shift(0, cfg.lsb[ch].nscalablelsbs,
                                  cfg.lsb[ch].bit_width_adjust);
        for (int i = 0; i < n; i++) {
            int pattern = (ch + 1) * 7 + i;          /* distinguishable */
            int low = legal_low_bits(pattern, cfg.lsb[ch].nscalablelsbs,
                                     shift, cfg.lsb[ch].bit_width_adjust);
            cfg.pcm[ch][i] = ((i - 4) * 513 + (ch - 2) * 911) * (1 << shift)
                             + low;
        }
    }

    struct xmd_frame_model m;
    TASK_CHECK(xmd_model_build(&cfg, &m) == 0);

    /* LSBs written at wire index i must be original channel i's pattern:
     * production never reorders the LSB planes. */
    for (int ch = 0; ch < 4; ch++) {
        if (!cfg.lsb[ch].nscalablelsbs)
            continue;
        int shift = m.shift[ch];
        for (int i = 0; i < n; i++) {
            int pattern = (ch + 1) * 7 + i;
            int want = legal_lsb_value(pattern, cfg.lsb[ch].nscalablelsbs,
                                       shift, cfg.lsb[ch].bit_width_adjust);
            CK(m.lsb[ch][i], want, "lsb ownership by original channel",
               "lsb", 0, 0, ch, i);
        }
    }

    /* Taking LSBs in coding order would instead pull original channel
     * orig_order[i]'s pattern into slot i; assert that this is different,
     * which is the exact mistake the production indexing avoids. */
    int coding_order_wrong = 0;
    for (int i = 0; i < 4; i++) {
        if (!cfg.lsb[i].nscalablelsbs || cfg.orig_order[i] == i)
            continue;
        int owner = cfg.orig_order[i];
        for (int s = 0; s < n; s++)
            if (m.lsb[i][s] != m.lsb[owner][s])
                coding_order_wrong = 1;
    }
    TASK_CHECK(coding_order_wrong);

    /* fixed_lsb_width overrides every per-channel width; rebuild the PCM
     * against shift=3 so the same low-bit patterns stay representable. */
    struct xmd_frame_cfg cfg_fixed = cfg;
    cfg_fixed.fixed_lsb_width = 3;
    for (int ch = 0; ch < 4; ch++) {
        int shift = xmd_lsb_shift(3, cfg_fixed.lsb[ch].nscalablelsbs,
                                  cfg_fixed.lsb[ch].bit_width_adjust);
        for (int i = 0; i < n; i++) {
            int pattern = (ch + 1) * 7 + i;
            int low = legal_low_bits(pattern, cfg_fixed.lsb[ch].nscalablelsbs,
                                     shift, cfg_fixed.lsb[ch].bit_width_adjust);
            cfg_fixed.pcm[ch][i] = ((i - 4) * 513 + (ch - 2) * 911)
                                   * (1 << shift) + low;
        }
    }
    struct xmd_frame_model m2;
    TASK_CHECK(xmd_model_build(&cfg_fixed, &m2) == 0);
    for (int ch = 0; ch < 4; ch++)
        CK(m2.shift[ch], 3, "fixed width applied", "lsb", 0, 0, ch, 0);
    return 0;
}

/* ================================================================== */
/* Bitstream group                                                     */
/* ================================================================== */

struct stream_case {
    struct xmd_frame_cfg cfg;
    struct xmd_frame_model model;
    struct xmd_seg_coding segs[XMD_MAX_SEGS];
    int nsegs;
    int seg_log2;
    const char *name;
};

static void linear_params(struct stream_case *sc)
{
    int nch = sc->cfg.nchannels;
    int nsegsamples = 1 << sc->seg_log2;
    for (int seg = 0; seg < sc->nsegs; seg++) {
        sc->segs[seg].common = 0;
        sc->segs[seg].reuse = 0;
        for (int ch = 0; ch < nch; ch++) {
            int width_a = 0, width_b = 0;
            int part_a = seg == 0 ? sc->cfg.pred[ch].adapt_order : 0;
            for (int n = 0; n < nsegsamples; n++) {
                int idx = seg * nsegsamples + n;
                int w = xmd_linear_signed_width(sc->model.resid[ch][idx]);
                if (n < part_a) {
                    if (w > width_a)
                        width_a = w;
                } else if (w > width_b) {
                    width_b = w;
                }
            }
            sc->segs[seg].rice[ch] = 0;
            sc->segs[seg].pa[ch] = width_a;
            sc->segs[seg].pb[ch] = width_b;
        }
    }
}

/* One common parameter set covers every channel of the segment, so the
 * widths take the maximum over channels. */
static void linear_common_params(struct stream_case *sc)
{
    int nch = sc->cfg.nchannels;
    int nsegsamples = 1 << sc->seg_log2;
    for (int seg = 0; seg < sc->nsegs; seg++) {
        int width_a = 0, width_b = 0;
        int highest = 0;
        for (int ch = 0; ch < nch; ch++)
            if (sc->cfg.pred[ch].adapt_order > highest)
                highest = sc->cfg.pred[ch].adapt_order;
        int part_a = seg == 0 ? highest : 0;
        for (int ch = 0; ch < nch; ch++) {
            for (int n = 0; n < nsegsamples; n++) {
                int idx = seg * nsegsamples + n;
                int w = xmd_linear_signed_width(sc->model.resid[ch][idx]);
                if (n < part_a) {
                    if (w > width_a)
                        width_a = w;
                } else if (w > width_b) {
                    width_b = w;
                }
            }
        }
        sc->segs[seg].common = 1;
        sc->segs[seg].reuse = 0;
        sc->segs[seg].rice[0] = 0;
        sc->segs[seg].pa[0] = width_a;
        sc->segs[seg].pb[0] = width_b;
    }
}

/* When segment 1 reuses segment 0 parameters and the codes are linear, widen
 * the segment 0 part A/part B widths so they also cover segment 1 residuals:
 * a reused segment keeps segment 0's part-A slice length. */
static void widen_linear_for_reuse(struct stream_case *sc)
{
    int nch = sc->cfg.nchannels;
    int nsegsamples = 1 << sc->seg_log2;
    if (sc->segs[0].common) {
        int highest = 0;
        for (int ch = 0; ch < nch; ch++)
            if (sc->cfg.pred[ch].adapt_order > highest)
                highest = sc->cfg.pred[ch].adapt_order;
        int need_a = 0, need_b = 0;
        for (int ch = 0; ch < nch; ch++)
            for (int n = 0; n < nsegsamples; n++) {
                int w = xmd_linear_signed_width(
                    sc->model.resid[ch][nsegsamples + n]);
                if (n < highest) {
                    if (w > need_a) need_a = w;
                } else if (w > need_b) {
                    need_b = w;
                }
            }
        sc->segs[0].pa[0] = DCA_MAX(sc->segs[0].pa[0], need_a);
        sc->segs[0].pb[0] = DCA_MAX(sc->segs[0].pb[0], need_b);
        return;
    }
    for (int ch = 0; ch < nch; ch++) {
        int order = sc->cfg.pred[ch].adapt_order;
        int need_a = 0, need_b = 0;
        for (int n = 0; n < nsegsamples; n++) {
            int w = xmd_linear_signed_width(
                sc->model.resid[ch][nsegsamples + n]);
            if (n < order) {
                if (w > need_a) need_a = w;
            } else if (w > need_b) {
                need_b = w;
            }
        }
        sc->segs[0].pa[ch] = DCA_MAX(sc->segs[0].pa[ch], need_a);
        sc->segs[0].pb[ch] = DCA_MAX(sc->segs[0].pb[ch], need_b);
    }
}

static void rice_params(struct stream_case *sc)
{
    int nch = sc->cfg.nchannels;
    int nsegsamples = 1 << sc->seg_log2;
    for (int seg = 0; seg < sc->nsegs; seg++) {
        sc->segs[seg].common = 0;
        for (int ch = 0; ch < nch; ch++) {
            unsigned max_z = 0;
            for (int n = 0; n < nsegsamples; n++) {
                unsigned z = xmd_zigzag(
                    sc->model.resid[ch][seg * nsegsamples + n]);
                if (z > max_z)
                    max_z = z;
            }
            int k = 0;
            while ((max_z >> k) > 6 && k < 8)
                k++;
            sc->segs[seg].rice[ch] = 1;
            sc->segs[seg].pa[ch] = k;
            sc->segs[seg].pb[ch] = k;
        }
    }
}

/* Full production path: xll_parse -> xll_filter_band_data ->
 * xll_assemble_msbs_lsbs, with every stage checked against model data. */
static int verify_frame(struct dcadec_context *ctx, struct xll_decoder *xll,
                        const struct stream_case *sc, const char *inst,
                        int frame_id, uint32_t *words)
{
    (void)ctx;
    const struct xmd_frame_cfg *cfg = &sc->cfg;
    const struct xmd_frame_model *m = &sc->model;
    int nch = cfg->nchannels;
    int ns = cfg->nsamples;

    int size = xmd_build_frame(cfg, m, sc->segs, sc->nsegs, sc->seg_log2,
                               (uint8_t *)words, FRAME_BYTES);
    TASK_CHECK(size > 0);

    struct exss_asset asset;
    memset(&asset, 0, sizeof(asset));
    asset.xll_size = size;
    int ret = xll_parse(xll, (uint8_t *)words, &asset);
    CK(ret, 0, "xll_parse result", inst, frame_id, 0, 0, 0);
    TASK_CHECK(xll->nfailedsegs == 0);
    CK(xll->frame_size, size, "closed frame size", inst, frame_id, 0, 0, 0);
    CK(xll->nframesamples, ns, "frame samples", inst, frame_id, 0, 0, 0);
    CK(xll->nframesegs, sc->nsegs, "frame segments", inst, frame_id, 0, 0, 0);
    CK(xll->nsegsamples, 1 << sc->seg_log2, "seg samples", inst,
       frame_id, 0, 0, 0);
    int has_lsb_section = 0;
    for (int ch = 0; ch < nch; ch++)
        if (cfg->lsb[ch].nscalablelsbs)
            has_lsb_section = 1;
    CK(xll->scalable_lsbs, has_lsb_section || cfg->fixed_lsb_width,
       "scalable flag", inst, frame_id, 0, 0, 0);
    CK(xll->fixed_lsb_width, cfg->fixed_lsb_width, "fixed lsb width",
       inst, frame_id, 0, 0, 0);

    struct xll_chset *chs = &xll->chset[0];
    CK(chs->nchannels, nch, "channel count", inst, frame_id, 0, 0, 0);
    CK(chs->freq, 48000, "sample rate", inst, frame_id, 0, 0, 0);
    CK(chs->pcm_bit_res, cfg->pcm_bits, "pcm bits", inst, frame_id, 0, 0, 0);
    CK(chs->storage_bit_res, cfg->storage_bits, "storage bits", inst,
       frame_id, 0, 0, 0);

    struct xll_band *band = &chs->bands[0];
    CK(band->decor_enabled, cfg->decor_enabled, "decor flag", inst,
       frame_id, 0, 0, 0);
    for (int ch = 0; ch < nch; ch++) {
        CK(band->orig_order[ch], cfg->orig_order[ch], "orig order",
           inst, frame_id, 0, ch, 0);
        CK(band->adapt_pred_order[ch], cfg->pred[ch].adapt_order,
           "adapt order", inst, frame_id, 0, ch, 0);
        CK(band->fixed_pred_order[ch], cfg->pred[ch].fixed_order,
           "fixed order", inst, frame_id, 0, ch, 0);
        CK(band->nscalablelsbs[ch], cfg->lsb[ch].nscalablelsbs,
           "scalable lsbs", inst, frame_id, 0, ch, 0);
        CK(band->bit_width_adjust[ch], cfg->lsb[ch].bit_width_adjust,
           "bit width adjust", inst, frame_id, 0, ch, 0);
        for (int j = 0; j < cfg->pred[ch].adapt_order; j++)
            CK(band->adapt_refl_coeff[ch][j],
               xmd_reflection_coeff(cfg->pred[ch].refl_index[j]),
               "refl coeff", inst, frame_id, 0, ch, j);
    }
    for (int p = 0; p < nch / 2; p++)
        CK(band->decor_coeff[p], cfg->decor_coeff[p], "decor coeff",
           inst, frame_id, 0, p, 0);

    /* Residuals straight out of the entropy decoder, before any filter. */
    for (int ch = 0; ch < nch; ch++)
        for (int n = 0; n < ns; n++)
            CK(band->msb_sample_buffer[ch][n], m->resid[ch][n],
               "unpacked residual", inst, frame_id, 0, ch, n);

    /* Coding parameters: after a full parse, chs only retains the last
     * segment's effective parameter set (a reused segment keeps the previous
     * values because the parser skips the parameter block entirely). */
    int last = sc->nsegs - 1;
    int reused = sc->segs[last].reuse;
    const struct xmd_seg_coding *eff = reused ? &sc->segs[0] : &sc->segs[last];
    CK(chs->seg_common, eff->common, "seg common", inst,
       frame_id, last, 0, 0);
    {
        int nparams = eff->common ? 1 : nch;
        for (int p = 0; p < nparams; p++) {
            CK(chs->rice_code_flag[p], eff->rice[p], "rice flag", inst,
               frame_id, last, p, 0);
            CK(chs->bitalloc_part_b[p], eff->pb[p], "part b width", inst,
               frame_id, last, p, 0);
            /* Part A survives only when the retained set came from seg 0. */
            int want_pa = reused ? eff->pa[p] : 0;
            CK(chs->bitalloc_part_a[p], want_pa, "part a width", inst,
               frame_id, last, p, 0);
        }
    }
    /* NAVI entries are one-based segment byte sizes and cover the band. */
    for (int seg = 0; seg < sc->nsegs; seg++)
        TASK_CHECK(xll->navi[seg] > 0);

    /* Snapshot the allocation padding of every physical MSB buffer before
     * filtering.  Decorrelation reorders the slot pointers, so the physical
     * buffers (not the post-filter slot indices) are what the filter must
     * leave untouched past the frame samples. */
    int *phys[XMD_MAX_CH];
    int msb_guard[XMD_MAX_CH][4];
    for (int ch = 0; ch < nch; ch++) {
        phys[ch] = band->msb_sample_buffer[ch];
        for (int g = 0; g < 4; g++)
            msb_guard[ch][g] = phys[ch][ns + g];
    }

    xll_filter_band_data(chs, XLL_BAND_0);

    /* After filtering, output planes are the original-domain MSBs. */
    for (int ch = 0; ch < nch; ch++) {
        CK((long)chs->out_sample_buffer[ch],
           (long)band->msb_sample_buffer[ch], "out pointer map", inst,
           frame_id, 0, ch, 0);
        for (int n = 0; n < ns; n++)
            CK(band->msb_sample_buffer[ch][n], m->msb_orig[ch][n],
               "reconstructed msb", inst, frame_id, 0, ch, n);
    }
    /* The padding of each physical buffer must be byte-for-byte unchanged. */
    for (int ch = 0; ch < nch; ch++)
        for (int g = 0; g < 4; g++)
            CK(phys[ch][ns + g], msb_guard[ch][g],
               "msb end sentinel", inst, frame_id, 0, ch, ns + g);

    /* LSB planes stay in wire order: index i holds original channel i bits.
     * When an LSB section exists every plane is allocated, even for channels
     * that carry no scalable bits. */
    for (int ch = 0; ch < nch; ch++) {
        if (cfg->lsb[ch].nscalablelsbs) {
            TASK_CHECK(band->lsb_sample_buffer[ch] != NULL);
            for (int n = 0; n < ns; n++)
                CK(band->lsb_sample_buffer[ch][n], m->lsb[ch][n],
                   "lsb plane content", inst, frame_id, 0, ch, n);
        } else {
            CK((long)(band->lsb_sample_buffer[ch] != NULL),
               has_lsb_section ? 1 : 0, "lsb plane presence", inst,
               frame_id, 0, ch, 0);
        }
    }

    xll_assemble_msbs_lsbs(chs, XLL_BAND_0);
    for (int ch = 0; ch < nch; ch++)
        for (int n = 0; n < ns; n++)
            CK(chs->out_sample_buffer[ch][n], cfg->pcm[ch][n],
               "final pcm", inst, frame_id, 0, ch, n);
    return 0;
}

static int make_mixed_case(struct stream_case *sc, int rice, int reuse)
{
    int nch = 3, ns = 16;
    memset(sc, 0, sizeof(*sc));
    sc->nsegs = 2;
    sc->seg_log2 = 3;
    sc->name = rice ? "rice" : "linear";
    struct xmd_frame_cfg *cfg = &sc->cfg;
    init_cfg(cfg, nch, ns, 24);

    /* Adaptive and fixed predictor channels in the same frame. */
    int refl0[2] = { 7, -11 };
    fill_predictor(&cfg->pred[0], 2, 0, refl0, 2);
    fill_predictor(&cfg->pred[1], 0, 2, NULL, 0);
    int refl2[1] = { -5 };
    fill_predictor(&cfg->pred[2], 1, 0, refl2, 1);

    cfg->decor_enabled = 1;
    cfg->orig_order[0] = 2;
    cfg->orig_order[1] = 0;
    cfg->orig_order[2] = 1;
    cfg->decor_coeff[0] = 8;          /* channel 2 is the odd unpaired one */

    cfg->lsb[0].nscalablelsbs = 2; cfg->lsb[0].bit_width_adjust = 0;
    cfg->lsb[1].nscalablelsbs = 1; cfg->lsb[1].bit_width_adjust = 1;
    cfg->lsb[2].nscalablelsbs = 0; cfg->lsb[2].bit_width_adjust = 1;

    for (int ch = 0; ch < nch; ch++) {
        int shift = xmd_lsb_shift(0, cfg->lsb[ch].nscalablelsbs,
                                  cfg->lsb[ch].bit_width_adjust);
        for (int i = 0; i < ns; i++) {
            int low = legal_low_bits(ch * 5 + i, cfg->lsb[ch].nscalablelsbs,
                                     shift, cfg->lsb[ch].bit_width_adjust);
            cfg->pcm[ch][i] = ((i - 7) * (211 + ch * 37)
                               + (ch - 1) * 1500) * (1 << shift) + low;
        }
    }
    if (xmd_model_build(cfg, &sc->model) != 0)
        return 1;
    if (rice)
        rice_params(sc);
    else
        linear_params(sc);
    if (reuse) {
        /* The second segment emits no parameter block, so the parameters
         * inherited from segment 0 must also cover segment 1 residuals. */
        if (!rice)
            widen_linear_for_reuse(sc);
        sc->segs[1] = sc->segs[0];
        sc->segs[1].reuse = 1;
    }
    return 0;
}

static int case_stream_linear_reuse(void)
{
    struct stream_case sc;
    TASK_CHECK(make_mixed_case(&sc, 0, 1) == 0);
    struct dcadec_context *ctx = dcadec_context_create(DCADEC_FLAG_STRICT);
    TASK_CHECK(ctx != NULL);
    struct xll_decoder *xll = ta_zalloc_size(ctx, sizeof(*xll));
    TASK_CHECK(xll != NULL);
    xll->ctx = ctx;
    xll->flags = DCADEC_FLAG_STRICT;
    uint32_t words[FRAME_BYTES / 4];
    int rc = verify_frame(ctx, xll, &sc, "linear-reuse", 0, words);
    dcadec_context_destroy(ctx);
    return rc;
}

static int case_stream_rice_change(void)
{
    struct stream_case sc;
    TASK_CHECK(make_mixed_case(&sc, 1, 0) == 0);       /* segment 1 changes */
    struct dcadec_context *ctx = dcadec_context_create(DCADEC_FLAG_STRICT);
    TASK_CHECK(ctx != NULL);
    struct xll_decoder *xll = ta_zalloc_size(ctx, sizeof(*xll));
    TASK_CHECK(xll != NULL);
    xll->ctx = ctx;
    xll->flags = DCADEC_FLAG_STRICT;
    uint32_t words[FRAME_BYTES / 4];
    int rc = verify_frame(ctx, xll, &sc, "rice-change", 0, words);
    dcadec_context_destroy(ctx);
    return rc;
}

/* Two channels sharing one common coding-parameter set per segment; the
 * second segment reuses the first one's parameters. */
static int case_stream_common_params(void)
{
    struct stream_case sc;
    memset(&sc, 0, sizeof(sc));
    sc.nsegs = 2;
    sc.seg_log2 = 3;
    struct xmd_frame_cfg *cfg = &sc.cfg;
    init_cfg(cfg, 2, 16, 16);
    int refl[1] = { 6 };
    fill_predictor(&cfg->pred[0], 1, 0, refl, 1);
    fill_predictor(&cfg->pred[1], 0, 2, NULL, 0);
    cfg->lsb[0].nscalablelsbs = 2;
    cfg->lsb[1].bit_width_adjust = 1;
    for (int ch = 0; ch < 2; ch++) {
        int shift = xmd_lsb_shift(0, cfg->lsb[ch].nscalablelsbs,
                                  cfg->lsb[ch].bit_width_adjust);
        for (int i = 0; i < 16; i++) {
            int low = cfg->lsb[ch].nscalablelsbs
                ? ((ch * 5 + i) & 3) << cfg->lsb[ch].bit_width_adjust
                : 0;
            cfg->pcm[ch][i] = ((i - 8) * (131 + ch * 53)
                               + (ch ? 300 : -300)) * (1 << shift) + low;
        }
    }
    TASK_CHECK(xmd_model_build(cfg, &sc.model) == 0);
    linear_common_params(&sc);
    widen_linear_for_reuse(&sc);
    sc.segs[1] = sc.segs[0];
    sc.segs[1].reuse = 1;

    struct dcadec_context *ctx = dcadec_context_create(DCADEC_FLAG_STRICT);
    TASK_CHECK(ctx != NULL);
    struct xll_decoder *xll = ta_zalloc_size(ctx, sizeof(*xll));
    TASK_CHECK(xll != NULL);
    xll->ctx = ctx;
    xll->flags = DCADEC_FLAG_STRICT;
    uint32_t words[FRAME_BYTES / 4];
    int rc = verify_frame(ctx, xll, &sc, "common-params", 0, words);
    dcadec_context_destroy(ctx);
    return rc;
}

/* Four-channel frame with pairwise decorrelation, a non-self-inverse map and
 * per-channel LSB patterns, followed by a second frame with different
 * predictor orders on the same decoder instance. */
static int case_stream_4ch_two_frames(void)
{
    struct dcadec_context *ctx = dcadec_context_create(DCADEC_FLAG_STRICT);
    TASK_CHECK(ctx != NULL);
    struct xll_decoder *xll = ta_zalloc_size(ctx, sizeof(*xll));
    TASK_CHECK(xll != NULL);
    xll->ctx = ctx;
    xll->flags = DCADEC_FLAG_STRICT;
    uint32_t words[FRAME_BYTES / 4];

    for (int frame_id = 0; frame_id < 2; frame_id++) {
        struct stream_case sc;
        memset(&sc, 0, sizeof(sc));
        sc.nsegs = 2;
        sc.seg_log2 = 3;
        struct xmd_frame_cfg *cfg = &sc.cfg;
        init_cfg(cfg, 4, 16, 24);
        cfg->decor_enabled = 1;
        cfg->orig_order[0] = 2;
        cfg->orig_order[1] = 3;
        cfg->orig_order[2] = 0;
        cfg->orig_order[3] = 1;
        cfg->decor_coeff[0] = frame_id ? -10 : 10;
        cfg->decor_coeff[1] = frame_id ? 6 : -6;

        /* Orders change between frames, including the adaptive channels. */
        int order0 = frame_id ? 1 : 3;
        int refl0[3] = { 4, -6, 9 };
        fill_predictor(&cfg->pred[0], order0, 0, refl0, 3);
        fill_predictor(&cfg->pred[1], 0, frame_id ? 1 : 2, NULL, 0);
        int refl2[2] = { frame_id ? -8 : 8, 3 };
        fill_predictor(&cfg->pred[2], 2, 0, refl2, 2);
        fill_predictor(&cfg->pred[3], 0, frame_id ? 3 : 1, NULL, 0);

        cfg->lsb[0].nscalablelsbs = 2; cfg->lsb[0].bit_width_adjust = 0;
        cfg->lsb[1].nscalablelsbs = 2; cfg->lsb[1].bit_width_adjust = 1;
        cfg->lsb[2].nscalablelsbs = 3; cfg->lsb[2].bit_width_adjust = 0;
        cfg->lsb[3].nscalablelsbs = 0; cfg->lsb[3].bit_width_adjust = 2;

        for (int ch = 0; ch < 4; ch++) {
            int shift = xmd_lsb_shift(0, cfg->lsb[ch].nscalablelsbs,
                                      cfg->lsb[ch].bit_width_adjust);
            for (int i = 0; i < 16; i++) {
                int low = legal_low_bits(ch * 11 + i * 3,
                                         cfg->lsb[ch].nscalablelsbs, shift,
                                         cfg->lsb[ch].bit_width_adjust);
                cfg->pcm[ch][i] = ((i - 7) * (97 + ch * 29)
                                   + (ch - 2) * 2400
                                   + frame_id * 13) * (1 << shift) + low;
            }
        }
        if (xmd_model_build(cfg, &sc.model) != 0)
            return 1;
        linear_params(&sc);
        sc.segs[1].reuse = frame_id ? 0 : 1;
        if (sc.segs[1].reuse) {
            widen_linear_for_reuse(&sc);
            sc.segs[1] = sc.segs[0];
            sc.segs[1].reuse = 1;
        }
        TASK_CHECK(verify_frame(ctx, xll, &sc, "4ch", frame_id,
                                words) == 0);
    }
    dcadec_context_destroy(ctx);
    return 0;
}

/* Two different materials parsed in interleaved order on one decoder, then
 * each material continues with another frame: reordered pointers from a
 * previous frame must never be treated as the next frame's coding order. */
static int case_stream_interleaved(void)
{
    struct dcadec_context *ctx = dcadec_context_create(DCADEC_FLAG_STRICT);
    TASK_CHECK(ctx != NULL);
    struct xll_decoder *xll = ta_zalloc_size(ctx, sizeof(*xll));
    TASK_CHECK(xll != NULL);
    xll->ctx = ctx;
    xll->flags = DCADEC_FLAG_STRICT;
    uint32_t words[FRAME_BYTES / 4];

    struct stream_case materials[2];
    for (int t = 0; t < 2; t++) {
        memset(&materials[t], 0, sizeof(materials[t]));
        materials[t].nsegs = 2;
        materials[t].seg_log2 = 3;
        struct xmd_frame_cfg *cfg = &materials[t].cfg;
        init_cfg(cfg, 2, 16, t ? 16 : 24);
        cfg->decor_enabled = 1;
        cfg->orig_order[0] = 1;
        cfg->orig_order[1] = 0;
        cfg->decor_coeff[0] = t ? -7 : 7;
        int refl[1] = { t ? -9 : 9 };
        fill_predictor(&cfg->pred[0], 1, 0, refl, 1);
        fill_predictor(&cfg->pred[1], 0, t ? 1 : 2, NULL, 0);
        cfg->lsb[0].nscalablelsbs = t ? 1 : 2;
        cfg->lsb[1].nscalablelsbs = t ? 0 : 1;
        cfg->lsb[1].bit_width_adjust = t ? 1 : 0;
        for (int ch = 0; ch < 2; ch++) {
            int shift = xmd_lsb_shift(0, cfg->lsb[ch].nscalablelsbs,
                                      cfg->lsb[ch].bit_width_adjust);
            int lsb_bits = cfg->lsb[ch].nscalablelsbs;
            for (int i = 0; i < 16; i++) {
                int low = 0;
                if (lsb_bits) {
                    int lval = ((t + 1) * (ch + 3) + i) & ((1 << lsb_bits) - 1);
                    low = lval << cfg->lsb[ch].bit_width_adjust;
                }
                cfg->pcm[ch][i] = ((i - 8) * (t ? -173 : 149)
                                   + (ch ? 800 : -800)) * (1 << shift) + low;
            }
        }
        TASK_CHECK(xmd_model_build(cfg, &materials[t].model) == 0);
        linear_params(&materials[t]);
        materials[t].segs[1].reuse = 0;
    }

    static const int schedule[4] = { 0, 1, 0, 1 };
    for (int f = 0; f < 4; f++) {
        int t = schedule[f];
        TASK_CHECK(verify_frame(ctx, xll, &materials[t],
                                t ? "matB" : "matA", f / 2, words) == 0);
    }
    dcadec_context_destroy(ctx);
    return 0;
}

/* A history reset at the segment boundary reproduces segment 0 but diverges
 * in segment 1; the continuous-history model and the production path agree. */
static int case_stream_segment_history(void)
{
    struct stream_case sc;
    memset(&sc, 0, sizeof(sc));
    sc.nsegs = 2;
    sc.seg_log2 = 3;
    struct xmd_frame_cfg *cfg = &sc.cfg;
    init_cfg(cfg, 1, 16, 16);
    int refl[2] = { 13, -7 };
    fill_predictor(&cfg->pred[0], 2, 0, refl, 2);
    for (int i = 0; i < 16; i++)
        cfg->pcm[0][i] = (i - 8) * (i - 8) - 40 + 3 * i;
    if (xmd_model_build(cfg, &sc.model) != 0)
        return 1;
    linear_params(&sc);
    widen_linear_for_reuse(&sc);
    sc.segs[1] = sc.segs[0];
    sc.segs[1].reuse = 1;

    /* Wrong decoder: prediction history restarts at each segment. */
    int wrong[NS_MAX];
    int coeff[XMD_MAX_ORDER];
    xmd_refl_to_direct(refl, 2, coeff);
    memcpy(wrong, sc.model.resid[0], sizeof(wrong));
    xmd_adapt_decode(wrong, 8, 2, coeff, wrong, NULL);
    xmd_adapt_decode(wrong + 8, 8, 2, coeff, wrong + 8, NULL);
    int matches_seg0 = 1, diverges_seg1 = 0;
    for (int i = 0; i < 8; i++)
        if (wrong[i] != cfg->pcm[0][i])
            matches_seg0 = 0;
    for (int i = 8; i < 16; i++)
        if (wrong[i] != cfg->pcm[0][i])
            diverges_seg1 = 1;
    TASK_CHECK(matches_seg0);
    TASK_CHECK(diverges_seg1);

    /* The continuous model matches across the boundary. */
    int good[NS_MAX];
    xmd_adapt_decode(sc.model.resid[0], 16, 2, coeff, good, NULL);
    for (int i = 0; i < 16; i++)
        CK(good[i], cfg->pcm[0][i], "continuous history", "history",
           0, i / 8, 0, i);

    struct dcadec_context *ctx = dcadec_context_create(DCADEC_FLAG_STRICT);
    TASK_CHECK(ctx != NULL);
    struct xll_decoder *xll = ta_zalloc_size(ctx, sizeof(*xll));
    TASK_CHECK(xll != NULL);
    xll->ctx = ctx;
    xll->flags = DCADEC_FLAG_STRICT;
    uint32_t words[FRAME_BYTES / 4];
    int rc = verify_frame(ctx, xll, &sc, "history", 0, words);
    dcadec_context_destroy(ctx);
    return rc;
}

/* ================================================================== */
/* Registration                                                        */
/* ================================================================== */

const struct task_case task_cases[] = {
    { "predictors", "adapt_orders_1_2_3_8_15", case_adapt_orders },
    { "predictors", "fixed_orders_0_to_3",     case_fixed_orders },
    { "predictors", "q16_negative_half_grid",  case_q16_half_grid },
    { "predictors", "clip23_prediction_limit", case_clip23_limit },

    { "ordering", "decor_3ch_cycle_unpaired",  case_decor_3ch_cycle },
    { "ordering", "decor_4ch_two_pairs",       case_decor_4ch },
    { "ordering", "lsb_ownership_and_widths",  case_lsb_ownership },

    { "bitstream", "linear_2seg_reuse",            case_stream_linear_reuse },
    { "bitstream", "rice_2seg_param_change",       case_stream_rice_change },
    { "bitstream", "common_params_reuse",          case_stream_common_params },
    { "bitstream", "decor_4ch_order_switch",       case_stream_4ch_two_frames },
    { "bitstream", "two_instances_interleaved",    case_stream_interleaved },
    { "bitstream", "segment_boundary_history",     case_stream_segment_history },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
