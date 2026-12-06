/*
 * xll_contract.c - Contract tests for the independent XLL reconstruction model.
 *
 * Registers three groups through task_support/check.h:
 *   predictors - adaptive orders 1/2/3/8/15, +/- reflection indices,
 *                asymmetric starts, fixed orders 0..3, explicit Q16 negative
 *                half-grid rounding and 23-bit prediction clamping.
 *   ordering   - 2/3/4 channels, coding-domain pairing vs orig_order,
 *                non-self-inverse permutations, distinct signed pair coeffs,
 *                odd unpaired tail, per-plane LSB patterns, scalable LSB /
 *                bit_width_adjust / fixed_lsb_width precedence.
 *   bitstream  - real C-bit-writer frames through xll_parse and the production
 *                filter/assemble order: two segments with reuse and with
 *                changed (linear->Rice) parameters, cross-segment history
 *                trap, two interleaved instances, same-instance reframe with
 *                order change, and CRC closure/corruption.
 *
 * No main() is defined here; task_support/driver.c supplies it.
 */
#include "task_support/check.h"
#include "tests/xll_model.h"
#include "tests/xll_fixture.h"
#include "libdcadec/common.h"
#include "libdcadec/xll_decoder.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Coordinate-tagged integer comparison                               */
/* ------------------------------------------------------------------ */

static int cmp_scalar(const char *inst, int frame, int seg, int ch, int sample,
                      const char *stage, int got, int want)
{
    int ok = (got == want);
    task_check(ok, stage, __FILE__, __LINE__);
    if (!ok) {
        fprintf(stderr,
                "XLL_MISMATCH instance=%s frame=%d segment=%d channel=%d "
                "sample=%d stage=%s actual=%d expected=%d\n",
                inst ? inst : "?", frame, seg, ch, sample, stage, got, want);
    }
    return ok ? 0 : 1;
}

static int cmp_array(const char *inst, int frame, int ch, const char *stage,
                     const int *got, const int *want, int n, int seg_samples)
{
    int fail = 0;
    for (int k = 0; k < n; k++) {
        int seg = (seg_samples > 0) ? k / seg_samples : -1;
        fail += cmp_scalar(inst, frame, seg, ch, k, stage, got[k], want[k]);
    }
    return fail;
}

/* Run one frame through the fixture and compare every staged result against
 * the independent model.  Returns the number of failed comparisons. */
static int verify_frame(struct xll_fx_instance *inst,
                        const struct xllm_spec *spec,
                        const struct xll_fx_plan *plan,
                        const char *iname, int frame)
{
    struct xllm_frame mf;
    int fail = 0;
    int N = spec->nch, NS = spec->nsamples, S = spec->seg_samples;

    if (xllm_build(spec, &mf) != 0) {
        fprintf(stderr, "XLL_SETUP instance=%s frame=%d xllm_build rejected spec\n",
                iname, frame);
        task_check(0, "xllm_build", __FILE__, __LINE__);
        return 1;
    }

    int rc = xll_fx_run(inst, spec, plan);
    struct xll_fx_result *r = &inst->res;
    fail += cmp_scalar(iname, frame, -1, -1, -1, "xll_parse return", rc, 0);
    if (rc != 0)
        return fail + 1;

    fail += cmp_scalar(iname, frame, -1, -1, -1, "parse_crc_closed",
                       r->parse_crc_ok, 1);
    fail += cmp_scalar(iname, frame, -1, -1, -1, "nfailedsegs",
                       r->nfailedsegs, 0);
    fail += cmp_scalar(iname, frame, -1, -1, -1, "nchsets",
                       r->nchsets, 1);
    fail += cmp_scalar(iname, frame, -1, -1, -1, "nchannels",
                       r->nchannels, N);
    fail += cmp_scalar(iname, frame, -1, -1, -1, "nframesamples",
                       r->nframesamples, NS);
    fail += cmp_scalar(iname, frame, -1, -1, -1, "sample_rate",
                       r->freq, 48000);
    fail += cmp_scalar(iname, frame, -1, -1, -1, "fixed_lsb_width",
                       r->fixed_lsb_width, spec->fixed_lsb_width);

    for (int i = 0; i < N; i++) {
        fail += cmp_scalar(iname, frame, -1, i, -1, "adapt_order",
                           r->adapt_order[i], spec->adapt_order[i]);
        fail += cmp_scalar(iname, frame, -1, i, -1, "fixed_order",
                           r->fixed_order[i], spec->fixed_order[i]);
        fail += cmp_scalar(iname, frame, -1, i, -1, "orig_order",
                           r->orig_order[i], spec->orig_order[i]);
        fail += cmp_scalar(iname, frame, -1, i, -1, "nscalablelsbs",
                           r->nscalablelsbs[i], spec->lsb_l[i]);
        fail += cmp_scalar(iname, frame, -1, i, -1, "bit_width_adjust",
                           r->bit_width_adjust[i], spec->lsb_adj[i]);
        fail += cmp_scalar(iname, frame, -1, i, -1, "canonical_msb_pointer",
                           r->msb_ptr_canonical[i], 1);
        fail += cmp_scalar(iname, frame, -1, i, -1, "out_pointer_matches_msb",
                           (r->out_ptr[i] == r->postfilter_msb_ptr[i]), 1);
        for (int j = 0; j < spec->adapt_order[i]; j++) {
            fail += cmp_scalar(iname, frame, -1, i, j,
                               "adapt_refl_coeff_table_value",
                               r->adapt_rc[i][j], mf.rc[i][j]);
        }
        if (i < N / 2)
            fail += cmp_scalar(iname, frame, -1, i / 2, -1, "decor_coeff",
                               r->decor_coeff[i / 2], spec->decor_coeff[i / 2]);

        /* Unpacked transport residuals, coding-slot order. */
        fail += cmp_array(iname, frame, i, "unpacked_residual_coding",
                          r->resid[i], mf.resid[i], NS, S);
        /* LSB section payload, packed in original-plane order.  Channels
         * with L=0 carry no LSB bits at all; on a reused instance their LSB
         * buffer may hold a previous frame's bytes, but assembly never
         * reads it for nscalablelsbs==0 (the final PCM check proves that). */
        if (spec->lsb_l[i] > 0) {
            fail += cmp_array(iname, frame, i, "unpacked_lsb_original_plane",
                              r->lsb[i], spec->lsb_pat[i], NS, S);
        }
        /* Reconstructed MSB planes after prediction+decor+restore. */
        fail += cmp_array(iname, frame, i, "reconstructed_msb_original_plane",
                          r->msb_plane[i], mf.msb_orig[i], NS, S);
        /* Final assembled PCM in original channel order. */
        fail += cmp_array(iname, frame, i, "final_pcm_original_plane",
                          r->pcm[i], spec->pcm[i], NS, S);

        if (r->tail_before[i][0] != XLL_FX_TAIL_SKIP) {
            int zero8[8] = {0, 0, 0, 0, 0, 0, 0, 0};
            fail += cmp_array(iname, frame, i, "tail_guard_before",
                              r->tail_before[i], zero8, 8, 0);
            fail += cmp_array(iname, frame, i, "tail_guard_after",
                              r->tail_after[i], zero8, 8, 0);
        }
    }
    return fail;
}

/* Fill linear width fields from the model's residual magnitudes so the
 * generated linear codes always carry their values (16-bit frames use the
 * nabits=4 field, max actual width 16). */
static void plan_autowidth_linear(const struct xllm_spec *s,
                                  const struct xllm_frame *mf,
                                  struct xll_fx_plan *p)
{
    int N = s->nch;
    for (int seg = 0; seg < 2; seg++) {
        struct xll_fx_seg *sg = &p->seg[seg];
        if (seg == 1 && sg->reuse)
            continue; /* segment 1 inherits segment 0 parameters */
        int nps = sg->common ? 1 : N;
        for (int k = 0; k < nps; k++) {
            if (sg->set[k].code != XLL_FX_LINEAR)
                continue;
            int mx = 0;
            if (sg->common) {
                for (int i = 0; i < N; i++)
                    if (mf->max_abs_resid[i] > mx)
                        mx = mf->max_abs_resid[i];
            } else {
                mx = mf->max_abs_resid[k];
            }
            int w = xllm_linear_width_for(mx);
            int maxw = (s->pcm_bits > 16) ? 32 : 16; /* nabits 5 vs 4 */
            if (w > maxw)
                w = maxw;
            if (w < 1)
                w = 1;
            sg->set[k].a_width = w;
            sg->set[k].b_width = w;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Predictors group: direct filter-entry cases with guarded buffers    */
/* ------------------------------------------------------------------ */

#define PRED_NS 64
#define PRED_GUARD 16
#define PRED_CANARY 0x5a5a0000

static int predictor_adaptive_matrix_run(void)
{
    int fail = 0;
    const int orders[5] = {1, 2, 3, 8, 15};

    for (unsigned oi = 0; oi < sizeof(orders) / sizeof(orders[0]); oi++) {
        int order = orders[oi];
        for (int variant = 0; variant < 3; variant++) {
            int rc[XLLM_MAX_ORDER];
            int q[XLLM_MAX_ORDER];
            int z[PRED_NS], c[PRED_NS], zd[PRED_NS];
            static int buf[PRED_NS + PRED_GUARD];
            char tag[32];
            snprintf(tag, sizeof(tag), "adapt-o%d-v%d", order, variant);

            for (int j = 0; j < order; j++) {
                int mag = ((j * 13 + order * 7 + variant * 11) % 120) + 1;
                int sign;
                if (variant == 0)
                    sign = +1; /* all positive reflection indices */
                else if (variant == 1)
                    sign = -1; /* all negative */
                else
                    sign = ((j + variant) & 1) ? -1 : +1; /* mixed */
                int idx = sign * mag;
                if (idx == -128)
                    idx = -127;
                rc[j] = xllm_refl_value(idx);
            }
            xllm_reflection_to_coeffs(rc, order, q);

            /* Deterministic bounded waveform with deliberately asymmetric
             * initial samples (negative / zero-ish / large first values). */
            for (int n = 0; n < PRED_NS; n++)
                z[n] = ((n * 37 + order * 101 + variant * 53) % 2001) - 1000;
            z[0] = -1234 + order * 37 + variant * 101;
            if (order > 1)
                z[1] = 67 + variant * 13 - order;
            if (order > 2)
                z[2] = -9 + order;

            xllm_adaptive_encode(z, PRED_NS, order, q, c);
            xllm_adaptive_decode(c, PRED_NS, order, q, zd);
            fail += cmp_array(tag, order * 10 + variant, 0, "model_decode",
                              zd, z, PRED_NS, 0);

            for (int i = 0; i < PRED_NS + PRED_GUARD; i++)
                buf[i] = PRED_CANARY + i;
            memcpy(buf, c, (size_t)PRED_NS * sizeof(int));

            struct xll_decoder d;
            struct xll_chset chs;
            struct xll_band *b;
            memset(&d, 0, sizeof(d));
            memset(&chs, 0, sizeof(chs));
            d.nframesamples = PRED_NS;
            chs.decoder = &d;
            chs.nchannels = 1;
            chs.nfreqbands = 1;
            b = &chs.bands[0];
            b->msb_sample_buffer[0] = buf;
            b->adapt_pred_order[0] = order;
            for (int j = 0; j < order; j++)
                b->adapt_refl_coeff[0][j] = rc[j];

            xll_filter_band_data(&chs, XLL_BAND_0);

            fail += cmp_array(tag, order * 10 + variant, 0,
                              "production_filter_output", buf, z, PRED_NS, 0);
            int guard_exp[PRED_GUARD];
            for (int g = 0; g < PRED_GUARD; g++)
                guard_exp[g] = PRED_CANARY + PRED_NS + g;
            fail += cmp_array(tag, order * 10 + variant, 0, "buffer_sentinel",
                              buf + PRED_NS, guard_exp, PRED_GUARD, 0);
        }
    }

    /* Hand-anchored coefficient expansion for rc indices 1 and 2:
     * rc0 = refl_table[1] = 3070, rc1 = refl_table[2] = 5110.
     * stage1: q[0] = 3070 + round16(5110*3070) = 3070 + 239 = 3309,
     *         q[1] = 5110. */
    int rc_hand[2] = {3070, 5110}, q_hand[2] = {0, 0};
    xllm_reflection_to_coeffs(rc_hand, 2, q_hand);
    TASK_CHECK(q_hand[0] == 3309);
    TASK_CHECK(q_hand[1] == 5110);

    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

static int predictor_fixed_orders_run(void)
{
    enum { NS = 32, G = 16 };
    int fail = 0;
    const int orders[4] = {0, 1, 2, 3};

    for (unsigned oi = 0; oi < sizeof(orders) / sizeof(orders[0]); oi++) {
        int p = orders[oi];
        for (int kind = 0; kind < 3; kind++) {
            int z[NS], c[NS];
            static int buf[NS + G];
            char tag[32];
            snprintf(tag, sizeof(tag), "fixed-o%d-k%d", p, kind);

            for (int n = 0; n < NS; n++) {
                if (kind == 0)
                    z[n] = (n < 16) ? -3 : 12;             /* step */
                else if (kind == 1)
                    z[n] = (n & 1) ? -9 : 9;               /* alternating */
                else
                    z[n] = n * n - 6 * n + 4;              /* nonlinear */
            }
            xllm_fixed_encode(z, NS, p, c);

            for (int i = 0; i < NS + G; i++)
                buf[i] = PRED_CANARY + i;
            memcpy(buf, c, (size_t)NS * sizeof(int));

            struct xll_decoder d;
            struct xll_chset chs;
            struct xll_band *b;
            memset(&d, 0, sizeof(d));
            memset(&chs, 0, sizeof(chs));
            d.nframesamples = NS;
            chs.decoder = &d;
            chs.nchannels = 1;
            chs.nfreqbands = 1;
            b = &chs.bands[0];
            b->msb_sample_buffer[0] = buf;
            b->fixed_pred_order[0] = p;

            xll_filter_band_data(&chs, XLL_BAND_0);
            fail += cmp_array(tag, p * 3 + kind, 0,
                              "production_fixed_output", buf, z, NS, 0);
            int guard_exp[G];
            for (int g = 0; g < G; g++)
                guard_exp[g] = PRED_CANARY + NS + g;
            fail += cmp_array(tag, p * 3 + kind, 0, "buffer_sentinel",
                              buf + NS, guard_exp, G, 0);
        }
    }
    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

static int predictor_rounding_clip_run(void)
{
    int fail = 0;

    /* Explicit Q16 rounding, negative values use floor((a+2^15)/2^16). */
    TASK_CHECK(xllm_round_pow2(-32768, 16) == 0);   /* exact -0.5 -> +inf */
    TASK_CHECK(xllm_round_pow2(-32769, 16) == -1);
    TASK_CHECK(xllm_round_pow2(32768, 16) == 1);    /* exact +0.5 -> up */
    TASK_CHECK(xllm_round_pow2(32767, 16) == 0);
    TASK_CHECK(xllm_round_pow2(-49152, 16) == -1);  /* -0.75 -> floor(-0.25) */
    TASK_CHECK(xllm_round_pow2(-98304, 16) == -1);  /* -1.5 -> -1 */
    TASK_CHECK(xllm_norm16(-32768) == 0);
    /* Q3 decorrelation rounding with a negative product. */
    TASK_CHECK(xllm_mul3(16, 5) == 10);             /* (80+4)/8 = 10 */
    TASK_CHECK(xllm_mul3(3, 5) == 2);               /* (15+4)/8 = 2 */
    TASK_CHECK(xllm_mul3(-8, 5) == -5);             /* floor(-36/8) = -5 */
    /* 23-bit clamp boundaries. */
    TASK_CHECK(xllm_clip23(8388607) == 8388607);
    TASK_CHECK(xllm_clip23(8388608) == 8388607);
    TASK_CHECK(xllm_clip23(-8388608) == -8388608);
    TASK_CHECK(xllm_clip23(-8388609) == -8388608);

    /* Real filter entry: order 1, rc=3 (direct struct, no table restriction),
     * history h=-32768, residual c[1]=0.  err = -32768*3 = -98304,
     * norm16 = -1, clip = -1, so sample1 = 0 - (-1) = 1.  This is the
     * hand-computable Q16 negative half-grid case through production. */
    {
        int buf[2 + PRED_GUARD];
        for (int i = 0; i < 2 + PRED_GUARD; i++)
            buf[i] = PRED_CANARY + i;
        buf[0] = -32768;
        buf[1] = 0;
        struct xll_decoder d;
        struct xll_chset chs;
        struct xll_band *b;
        memset(&d, 0, sizeof(d));
        memset(&chs, 0, sizeof(chs));
        d.nframesamples = 2;
        chs.decoder = &d;
        chs.nchannels = 1;
        chs.nfreqbands = 1;
        b = &chs.bands[0];
        b->msb_sample_buffer[0] = buf;
        b->adapt_pred_order[0] = 1;
        b->adapt_refl_coeff[0][0] = 3;
        xll_filter_band_data(&chs, XLL_BAND_0);
        fail += cmp_scalar("round-neg-half", 1, 0, 0, 1, "q16_negative_half_output",
                           buf[1], 1);
        fail += cmp_scalar("round-neg-half", 1, 0, 0, 0, "raw_start_unchanged",
                           buf[0], -32768);
        int guard_exp[PRED_GUARD];
        for (int g = 0; g < PRED_GUARD; g++)
            guard_exp[g] = PRED_CANARY + 2 + g;
        fail += cmp_array("round-neg-half", 1, 0, "buffer_sentinel",
                          buf + 2, guard_exp, PRED_GUARD, 0);
    }

    /* Positive half tie through the real filter: h=32768, rc=1 ->
     * norm16(32768)=1 -> sample1 = 0-1 = -1. */
    {
        int buf[2 + PRED_GUARD];
        for (int i = 0; i < 2 + PRED_GUARD; i++)
            buf[i] = PRED_CANARY + i;
        buf[0] = 32768;
        buf[1] = 0;
        struct xll_decoder d;
        struct xll_chset chs;
        struct xll_band *b;
        memset(&d, 0, sizeof(d));
        memset(&chs, 0, sizeof(chs));
        d.nframesamples = 2;
        chs.decoder = &d;
        chs.nchannels = 1;
        chs.nfreqbands = 1;
        b = &chs.bands[0];
        b->msb_sample_buffer[0] = buf;
        b->adapt_pred_order[0] = 1;
        b->adapt_refl_coeff[0][0] = 1;
        xll_filter_band_data(&chs, XLL_BAND_0);
        fail += cmp_scalar("round-pos-half", 1, 0, 0, 1, "q16_positive_half_output",
                           buf[1], -1);
    }

    /* Exact 23-bit clamp boundary with rc=2^16: norm16(h*2^16)=h.
     * h=+2^23 -> prediction 2^23 saturates to 2^23-1 -> out = -(2^23-1).
     * h=-2^23 -> prediction -2^23 stays at the negative limit -> out = 2^23. */
    {
        int buf[2];
        buf[0] = 8388608;
        buf[1] = 0;
        struct xll_decoder d;
        struct xll_chset chs;
        struct xll_band *b;
        memset(&d, 0, sizeof(d));
        memset(&chs, 0, sizeof(chs));
        d.nframesamples = 2;
        chs.decoder = &d;
        chs.nchannels = 1;
        chs.nfreqbands = 1;
        b = &chs.bands[0];
        b->msb_sample_buffer[0] = buf;
        b->adapt_pred_order[0] = 1;
        b->adapt_refl_coeff[0][0] = 65536;
        xll_filter_band_data(&chs, XLL_BAND_0);
        fail += cmp_scalar("clip-pos-boundary", 1, 0, 0, 1, "clip23_positive",
                           buf[1], -8388607);

        buf[0] = -8388608;
        buf[1] = 0;
        xll_filter_band_data(&chs, XLL_BAND_0);
        fail += cmp_scalar("clip-neg-boundary", 1, 0, 0, 1, "clip23_negative",
                           buf[1], 8388608);
    }

    /* Real table reflection coefficient (index 127 -> 65491) with a large
     * history: the unclamped Q16 prediction far exceeds 23 bits and must
     * saturate; outputs are the exact clamp literals.  No float anywhere. */
    {
        int rc = xllm_refl_value(127);
        TASK_CHECK(rc == 65491);
        int64_t prod = (int64_t)10000000 * rc;
        TASK_CHECK(xllm_norm16(prod) > 8388607);
        TASK_CHECK(xllm_clip23(xllm_norm16(prod)) == 8388607);
        TASK_CHECK(xllm_clip23(xllm_norm16(-prod)) == -8388608);

        int buf[2];
        buf[0] = 10000000;
        buf[1] = 0;
        struct xll_decoder d;
        struct xll_chset chs;
        struct xll_band *b;
        memset(&d, 0, sizeof(d));
        memset(&chs, 0, sizeof(chs));
        d.nframesamples = 2;
        chs.decoder = &d;
        chs.nchannels = 1;
        chs.nfreqbands = 1;
        b = &chs.bands[0];
        b->msb_sample_buffer[0] = buf;
        b->adapt_pred_order[0] = 1;
        b->adapt_refl_coeff[0][0] = rc;
        xll_filter_band_data(&chs, XLL_BAND_0);
        fail += cmp_scalar("clip-table-overflow-pos", 1, 0, 0, 1,
                           "clamped_output_pos", buf[1], -8388607);

        buf[0] = -10000000;
        buf[1] = 0;
        xll_filter_band_data(&chs, XLL_BAND_0);
        fail += cmp_scalar("clip-table-overflow-neg", 1, 0, 0, 1,
                           "clamped_output_neg", buf[1], 8388608);
    }

    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Ordering group                                                     */
/* ------------------------------------------------------------------ */

/* Deterministic bounded MSB-plane waveform in [-120,120]. */
static int mwave(int n, int a, int b)
{
    return ((n * a + b) % 241) - 120;
}

/* Deterministic wider waveform for 24-bit-range material. */
static int mwave_big(int n, int a, int b, int mod)
{
    return ((n * a + b) % mod) - mod / 2;
}

/* Distinct per-channel raw LSB pattern masked to L bits. */
static int lpat(int n, int ch, int L, int seed)
{
    if (L <= 0)
        return 0;
    unsigned mask = (1u << L) - 1u;
    return (int)((unsigned)(n * (3 + ch * 2) + ch * 5 + seed + (n >> 1) * ch)
                 & mask);
}

/* Author declared PCM from the chosen MSB plane M and raw LSB pattern using
 * the exact assembly formula the production decoder implements. */
static int author_pcm(struct xllm_spec *s, int ch, const int *M)
{
    int S = xllm_lsb_shift(s->lsb_l[ch], s->lsb_adj[ch], s->fixed_lsb_width);
    int64_t den = S ? ((int64_t)1 << S) : 1;
    int lo = (s->pcm_bits == 24) ? -8388608 : -32768;
    int hi = (s->pcm_bits == 24) ? 8388607 : 32767;
    for (int n = 0; n < s->nsamples; n++) {
        int64_t x = (int64_t)M[n] * den +
                    ((int64_t)s->lsb_pat[ch][n] << s->lsb_adj[ch]);
        if (x < lo || x > hi) {
            fprintf(stderr, "XLL_SETUP channel=%d sample=%d pcm=%lld out of %d-bit range\n",
                    ch, n, (long long)x, s->pcm_bits);
            return 1;
        }
        s->pcm[ch][n] = (int)x;
    }
    return 0;
}

/* The fully hand-computable worked example from XLL_RECONSTRUCTION.md, run
 * directly against xll_filter_band_data/xll_assemble_msbs_lsbs with guarded
 * buffers (no bitstream), and cross-checked through xllm_build from the
 * declared PCM. */
static int order_doc_worked_example_run(void)
{
    int fail = 0;
    enum { NS = 4, G = 16 };

    struct xllm_spec s;
    memset(&s, 0, sizeof(s));
    s.nch = 2; s.nsamples = NS; s.nseg = 2; s.seg_samples = 2; s.pcm_bits = 16;
    s.decor_enabled = 1;
    s.orig_order[0] = 1; s.orig_order[1] = 0;   /* coding0 -> plane1, coding1 -> plane0 */
    s.decor_coeff[0] = 5;                        /* Q3 rounding gives the -5 case */
    s.adapt_order[0] = 2;
    s.refl_idx[0][0] = 1;                        /* rc 3070 */
    s.refl_idx[0][1] = 2;                        /* rc 5110 */
    s.adapt_order[1] = 0;
    s.fixed_order[1] = 1;
    s.lsb_l[0] = 2; s.lsb_adj[0] = 0;
    s.lsb_pat[0][0] = 1; s.lsb_pat[0][1] = 3;
    s.lsb_pat[0][2] = 0; s.lsb_pat[0][3] = 2;
    s.lsb_l[1] = 1; s.lsb_adj[1] = 1;
    s.lsb_pat[1][0] = 0; s.lsb_pat[1][1] = 1;
    s.lsb_pat[1][2] = 1; s.lsb_pat[1][3] = 0;
    s.pcm[0][0] = 49; s.pcm[0][1] = 3; s.pcm[0][2] = 24; s.pcm[0][3] = 58;
    s.pcm[1][0] = 32; s.pcm[1][1] = -14; s.pcm[1][2] = 8; s.pcm[1][3] = 20;

    struct xllm_frame mf;
    TASK_CHECK(xllm_build(&s, &mf) == 0);

    /* Model inverse must recover the hand-derived transport residuals. */
    const int c0_want[NS] = {16, -8, 4, 10};
    const int c1_want[NS] = {2, 3, -1, 4};
    const int m0_want[NS] = {12, 0, 6, 14};   /* original plane 0 MSB */
    const int m1_want[NS] = {16, -8, 3, 10};   /* original plane 1 MSB */
    fail += cmp_array("doc-example", 1, 0, "model_resid_coding0",
                      mf.resid[0], c0_want, NS, 0);
    fail += cmp_array("doc-example", 1, 1, "model_resid_coding1",
                      mf.resid[1], c1_want, NS, 0);
    fail += cmp_array("doc-example", 1, 0, "model_msb_plane0",
                      mf.msb_orig[0], m0_want, NS, 0);
    fail += cmp_array("doc-example", 1, 1, "model_msb_plane1",
                      mf.msb_orig[1], m1_want, NS, 0);
    TASK_CHECK(mf.shift[0] == 2);
    TASK_CHECK(mf.shift[1] == 1);

    static int cd0[NS + G], cd1[NS + G];
    int lsb0[NS] = {1, 3, 0, 2};
    int lsb1[NS] = {0, 1, 1, 0};
    for (int i = 0; i < NS + G; i++) {
        cd0[i] = PRED_CANARY + i;
        cd1[i] = PRED_CANARY + 0x100 + i;
    }
    memcpy(cd0, c0_want, NS * sizeof(int));
    memcpy(cd1, c1_want, NS * sizeof(int));

    struct xll_decoder d;
    struct xll_chset chs;
    struct xll_band *b;
    memset(&d, 0, sizeof(d));
    memset(&chs, 0, sizeof(chs));
    d.nframesamples = NS;
    chs.decoder = &d;
    chs.nchannels = 2;
    chs.nfreqbands = 1;
    b = &chs.bands[0];
    b->msb_sample_buffer[0] = cd0;
    b->msb_sample_buffer[1] = cd1;
    b->adapt_pred_order[0] = 2;
    b->adapt_refl_coeff[0][0] = 3070;
    b->adapt_refl_coeff[0][1] = 5110;
    b->fixed_pred_order[1] = 1;
    b->decor_enabled = 1;
    b->decor_coeff[0] = 5;
    b->orig_order[0] = 1;
    b->orig_order[1] = 0;
    b->nscalablelsbs[0] = 2;
    b->nscalablelsbs[1] = 1;
    b->bit_width_adjust[0] = 0;
    b->bit_width_adjust[1] = 1;
    b->lsb_sample_buffer[0] = lsb0;
    b->lsb_sample_buffer[1] = lsb1;

    xll_filter_band_data(&chs, XLL_BAND_0);

    /* Restore happens only after decorrelation: plane 0 owns coding slot 1. */
    TASK_CHECK(b->msb_sample_buffer[0] == cd1);
    TASK_CHECK(b->msb_sample_buffer[1] == cd0);
    TASK_CHECK(chs.out_sample_buffer[0] == cd1);
    TASK_CHECK(chs.out_sample_buffer[1] == cd0);
    fail += cmp_array("doc-example", 1, 0, "postfilter_plane0",
                      cd1, m0_want, NS, 0);
    fail += cmp_array("doc-example", 1, 1, "postfilter_plane1",
                      cd0, m1_want, NS, 0);

    xll_assemble_msbs_lsbs(&chs, XLL_BAND_0);

    const int pcm0_want[NS] = {49, 3, 24, 58};
    const int pcm1_want[NS] = {32, -14, 8, 20};
    fail += cmp_array("doc-example", 1, 0, "final_plane0", cd1, pcm0_want, NS, 0);
    fail += cmp_array("doc-example", 1, 1, "final_plane1", cd0, pcm1_want, NS, 0);

    int g0[G], g1[G];
    for (int g = 0; g < G; g++) {
        g0[g] = PRED_CANARY + NS + g;
        g1[g] = PRED_CANARY + 0x100 + NS + g;
    }
    fail += cmp_array("doc-example", 1, 0, "sentinel_cd0", cd0 + NS, g0, G, 0);
    fail += cmp_array("doc-example", 1, 1, "sentinel_cd1", cd1 + NS, g1, G, 0);

    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* O2: 3 channels, non-self-inverse 3-cycle orig [1,2,0], one signed pair
 * coefficient (-17), odd unpaired channel 2, distinct LSB patterns and
 * mixed L/A rules.  Two segments, segment 1 reuses parameters. */
static void build_o2_three_ch(struct xllm_spec *s, struct xll_fx_plan *p)
{
    memset(s, 0, sizeof(*s));
    memset(p, 0, sizeof(*p));
    s->nch = 3;
    s->nsamples = 32;
    s->nseg = 2;
    s->seg_samples = 16;
    s->pcm_bits = 16;
    s->decor_enabled = 1;
    s->orig_order[0] = 1;
    s->orig_order[1] = 2;
    s->orig_order[2] = 0;
    s->decor_coeff[0] = -17;
    s->adapt_order[0] = 3;
    s->refl_idx[0][0] = 2;
    s->refl_idx[0][1] = -5;
    s->refl_idx[0][2] = 9;
    s->adapt_order[1] = 0;
    s->fixed_order[1] = 2;
    s->adapt_order[2] = 1;
    s->refl_idx[2][0] = 4;
    s->lsb_l[0] = 3; s->lsb_adj[0] = 0;
    s->lsb_l[1] = 2; s->lsb_adj[1] = 1;
    s->lsb_l[2] = 1; s->lsb_adj[2] = 2;

    int M[3][XLLM_MAX_SAMPLES];
    for (int ch = 0; ch < 3; ch++) {
        for (int n = 0; n < s->nsamples; n++)
            M[ch][n] = mwave(n, 17 + ch * 11, 23 + ch * 7);
        for (int n = 0; n < s->nsamples; n++)
            s->lsb_pat[ch][n] = lpat(n, ch, s->lsb_l[ch], 3);
        author_pcm(s, ch, M[ch]);
    }

    p->sn_bits = 10;
    p->fn_bits = 16;
    p->seg[0].common = 0;
    for (int i = 0; i < 3; i++)
        p->seg[0].set[i].code = XLL_FX_LINEAR;
    p->seg[1].reuse = 1;
}

static int order_3ch_cycle_run(void)
{
    struct xllm_spec s;
    struct xll_fx_plan p;
    build_o2_three_ch(&s, &p);
    struct xllm_frame mf;
    int fail = 0;
    TASK_CHECK(xllm_build(&s, &mf) == 0);
    /* The odd tail channel must pass through decor untouched in the model. */
    for (int n = 0; n < s.nsamples; n++)
        fail += cmp_scalar("O2-3ch", 2, n / s.seg_samples, 2, n,
                           "unpaired_tail_identity", mf.z_coding[2][n],
                           mf.w_coding[2][n]);
    plan_autowidth_linear(&s, &mf, &p);
    struct xll_fx_instance *inst = NULL;
    TASK_CHECK(xll_fx_instance_create(&inst) == 0);
    fail += verify_frame(inst, &s, &p, "O2-3ch-cycle", 2);
    xll_fx_instance_destroy(inst);
    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* O3: 4 channels, non-self-inverse 4-cycle orig [2,0,3,1], two pairs with
 * different-sign coefficients (+8/-23), per-plane distinct LSB widths;
 * segment 0 uses per-channel linear codes, segment 1 changes to one common
 * Rice parameter block. */
static void build_o3_four_ch(struct xllm_spec *s, struct xll_fx_plan *p)
{
    memset(s, 0, sizeof(*s));
    memset(p, 0, sizeof(*p));
    s->nch = 4;
    s->nsamples = 32;
    s->nseg = 2;
    s->seg_samples = 16;
    s->pcm_bits = 16;
    s->decor_enabled = 1;
    s->orig_order[0] = 2;
    s->orig_order[1] = 0;
    s->orig_order[2] = 3;
    s->orig_order[3] = 1;
    s->decor_coeff[0] = 8;
    s->decor_coeff[1] = -23;
    s->adapt_order[0] = 2;
    s->refl_idx[0][0] = 3;
    s->refl_idx[0][1] = -7;
    s->adapt_order[1] = 1;
    s->refl_idx[1][0] = -6;
    s->adapt_order[2] = 0;
    s->fixed_order[2] = 1;
    s->adapt_order[3] = 0;
    s->fixed_order[3] = 0;
    s->lsb_l[0] = 4; s->lsb_adj[0] = 0;
    s->lsb_l[1] = 2; s->lsb_adj[1] = 2;
    s->lsb_l[2] = 1; s->lsb_adj[2] = 0;
    s->lsb_l[3] = 3; s->lsb_adj[3] = 1;

    int M[4][XLLM_MAX_SAMPLES];
    for (int ch = 0; ch < 4; ch++) {
        for (int n = 0; n < s->nsamples; n++)
            M[ch][n] = mwave(n, 19 + ch * 9, 31 + ch * 5);
        for (int n = 0; n < s->nsamples; n++)
            s->lsb_pat[ch][n] = lpat(n, ch, s->lsb_l[ch], 7);
        author_pcm(s, ch, M[ch]);
    }

    p->sn_bits = 10;
    p->fn_bits = 16;
    p->seg[0].common = 0;
    for (int i = 0; i < 4; i++)
        p->seg[0].set[i].code = XLL_FX_LINEAR;
    p->seg[1].reuse = 0;
    p->seg[1].common = 1;
    p->seg[1].set[0].code = XLL_FX_RICE;
    p->seg[1].set[0].b_width = 3;
}

static int order_4ch_cycle_run(void)
{
    struct xllm_spec s;
    struct xll_fx_plan p;
    build_o3_four_ch(&s, &p);
    struct xllm_frame mf;
    int fail = 0;
    TASK_CHECK(xllm_build(&s, &mf) == 0);
    plan_autowidth_linear(&s, &mf, &p);
    struct xll_fx_instance *inst = NULL;
    TASK_CHECK(xll_fx_instance_create(&inst) == 0);
    fail += verify_frame(inst, &s, &p, "O3-4ch-cycle", 3);
    /* The last parsed block is the fresh common Rice block. */
    TASK_CHECK(inst->res.seg_common == 1);
    TASK_CHECK(inst->res.rice_flag[0] == 1);
    TASK_CHECK(inst->res.bitalloc_part_b[0] == 3);
    TASK_CHECK(inst->res.nsamples_part_a[0] == 0);
    xll_fx_instance_destroy(inst);
    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* O4: 24-bit declared PCM with common fixed_lsb_width=2 taking priority over
 * per-channel L/A: one plane has scalable LSBs plus adjust, one plane has no
 * LSB data at all but is still shifted by the common width, one clean plane. */
static void build_o4_fixed_width(struct xllm_spec *s, struct xll_fx_plan *p)
{
    memset(s, 0, sizeof(*s));
    memset(p, 0, sizeof(*p));
    s->nch = 3;
    s->nsamples = 32;
    s->nseg = 2;
    s->seg_samples = 16;
    s->pcm_bits = 24;
    s->decor_enabled = 0;
    s->orig_order[0] = 0;
    s->orig_order[1] = 1;
    s->orig_order[2] = 2;
    s->fixed_lsb_width = 2;
    s->adapt_order[0] = 1;
    s->refl_idx[0][0] = 5;
    s->adapt_order[1] = 0;
    s->fixed_order[1] = 1;
    s->adapt_order[2] = 0;
    s->lsb_l[0] = 3; s->lsb_adj[0] = 1;
    s->lsb_l[1] = 0; s->lsb_adj[1] = 3;
    s->lsb_l[2] = 2; s->lsb_adj[2] = 0;

    int M[3][XLLM_MAX_SAMPLES];
    for (int n = 0; n < s->nsamples; n++) {
        M[0][n] = mwave_big(n, 29, 17, 700001);   /* +-350k */
        M[1][n] = mwave_big(n, 41, 9, 3800001);    /* +-1.9M -> *4 < 2^23 */
        M[2][n] = mwave(n, 23, 11);
    }
    for (int ch = 0; ch < 3; ch++)
        for (int n = 0; n < s->nsamples; n++)
            s->lsb_pat[ch][n] = lpat(n, ch, s->lsb_l[ch], 11);
    author_pcm(s, 0, M[0]);
    author_pcm(s, 1, M[1]);
    author_pcm(s, 2, M[2]);

    p->sn_bits = 10;
    p->fn_bits = 16;
    p->seg[0].common = 1;
    p->seg[0].set[0].code = XLL_FX_LINEAR;
    p->seg[1].reuse = 1;
}

static int order_lsb_fixed_priority_run(void)
{
    struct xllm_spec s;
    struct xll_fx_plan p;
    build_o4_fixed_width(&s, &p);
    struct xllm_frame mf;
    int fail = 0;
    TASK_CHECK(xllm_build(&s, &mf) == 0);
    TASK_CHECK(mf.shift[0] == 2);
    TASK_CHECK(mf.shift[1] == 2);
    TASK_CHECK(mf.shift[2] == 2);
    plan_autowidth_linear(&s, &mf, &p);
    struct xll_fx_instance *inst = NULL;
    TASK_CHECK(xll_fx_instance_create(&inst) == 0);
    fail += verify_frame(inst, &s, &p, "O4-fixed-width-24bit", 4);
    TASK_CHECK(inst->xll->chset[0].pcm_bit_res == 24);
    TASK_CHECK(inst->xll->chset[0].storage_bit_res == 24);
    xll_fx_instance_destroy(inst);
    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* O5: common scalable flag on but no LSB payload anywhere: plane 0 has only
 * bit_width_adjust=2 (shift 2 via the adjust path), plane 1 has L=A=0
 * (shift 0, assembly leaves the MSB untouched). */
static void build_o5_adjust_only(struct xllm_spec *s, struct xll_fx_plan *p)
{
    memset(s, 0, sizeof(*s));
    memset(p, 0, sizeof(*p));
    s->nch = 2;
    s->nsamples = 16;
    s->nseg = 2;
    s->seg_samples = 8;
    s->pcm_bits = 16;
    s->decor_enabled = 0;
    s->orig_order[0] = 0;
    s->orig_order[1] = 1;
    s->adapt_order[0] = 0;
    s->fixed_order[0] = 1;
    s->adapt_order[1] = 0;
    s->fixed_order[1] = 0;
    s->lsb_l[0] = 0; s->lsb_adj[0] = 2;
    s->lsb_l[1] = 0; s->lsb_adj[1] = 0;

    int M[2][XLLM_MAX_SAMPLES];
    for (int ch = 0; ch < 2; ch++)
        for (int n = 0; n < s->nsamples; n++)
            M[ch][n] = mwave(n, 13 + ch * 7, 5 + ch * 3);
    author_pcm(s, 0, M[0]);
    author_pcm(s, 1, M[1]);

    p->sn_bits = 8;
    p->fn_bits = 16;
    p->seg[0].common = 0;
    p->seg[0].set[0].code = XLL_FX_LINEAR;
    p->seg[0].set[1].code = XLL_FX_LINEAR;
    p->seg[1].reuse = 1;
}

static int order_adjust_only_run(void)
{
    struct xllm_spec s;
    struct xll_fx_plan p;
    build_o5_adjust_only(&s, &p);
    struct xllm_frame mf;
    int fail = 0;
    TASK_CHECK(xllm_build(&s, &mf) == 0);
    TASK_CHECK(mf.shift[0] == 2);
    TASK_CHECK(mf.shift[1] == 0);
    plan_autowidth_linear(&s, &mf, &p);
    struct xll_fx_instance *inst = NULL;
    TASK_CHECK(xll_fx_instance_create(&inst) == 0);
    fail += verify_frame(inst, &s, &p, "O5-adjust-only", 5);
    TASK_CHECK(inst->res.lsb_section_size == 0);
    xll_fx_instance_destroy(inst);
    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Bitstream group                                                    */
/* ------------------------------------------------------------------ */

/* B1 flagship: 4 channels, order 15 adaptive + order 3 adaptive + fixed
 * orders 2/0 in one frame, per-channel independent linear parameters, two
 * differently signed pair coefficients, a non-self-inverse 4-cycle mapping,
 * nonempty per-plane LSB region, and segment 1 reusing segment 0 params. */
static void build_b1_mixed(struct xllm_spec *s, struct xll_fx_plan *p)
{
    memset(s, 0, sizeof(*s));
    memset(p, 0, sizeof(*p));
    s->nch = 4;
    s->nsamples = 32;
    s->nseg = 2;
    s->seg_samples = 16;
    s->pcm_bits = 16;
    s->decor_enabled = 1;
    s->orig_order[0] = 1;
    s->orig_order[1] = 3;
    s->orig_order[2] = 0;
    s->orig_order[3] = 2;
    s->decor_coeff[0] = 7;
    s->decor_coeff[1] = -13;

    s->adapt_order[0] = 15;
    for (int j = 0; j < 15; j++) {
        int mag = ((j * 13 + 7) % 119) + 1;
        int sign = (j & 1) ? -1 : +1;
        s->refl_idx[0][j] = sign * mag;
    }
    s->adapt_order[1] = 3;
    s->refl_idx[1][0] = 4;
    s->refl_idx[1][1] = -11;
    s->refl_idx[1][2] = 22;
    s->adapt_order[2] = 0;
    s->fixed_order[2] = 2;
    s->adapt_order[3] = 0;
    s->fixed_order[3] = 0;

    s->lsb_l[0] = 3; s->lsb_adj[0] = 0;
    s->lsb_l[1] = 2; s->lsb_adj[1] = 1;
    s->lsb_l[2] = 4; s->lsb_adj[2] = 0;
    s->lsb_l[3] = 1; s->lsb_adj[3] = 2;

    int M[4][XLLM_MAX_SAMPLES];
    for (int ch = 0; ch < 4; ch++) {
        for (int n = 0; n < s->nsamples; n++)
            M[ch][n] = mwave(n, 23 + ch * 7, 41 + ch * 13);
        for (int n = 0; n < s->nsamples; n++)
            s->lsb_pat[ch][n] = lpat(n, ch, s->lsb_l[ch], 13);
        author_pcm(s, ch, M[ch]);
    }

    p->sn_bits = 10;
    p->fn_bits = 16;
    p->seg[0].common = 0;
    for (int i = 0; i < 4; i++)
        p->seg[0].set[i].code = XLL_FX_LINEAR;
    p->seg[1].reuse = 1;
}

static int bitstream_reuse_mixed_run(void)
{
    struct xllm_spec s;
    struct xll_fx_plan p;
    build_b1_mixed(&s, &p);
    struct xllm_frame mf;
    int fail = 0;
    TASK_CHECK(xllm_build(&s, &mf) == 0);
    plan_autowidth_linear(&s, &mf, &p);
    struct xll_fx_instance *inst = NULL;
    TASK_CHECK(xll_fx_instance_create(&inst) == 0);
    fail += verify_frame(inst, &s, &p, "B1-mixed-reuse", 1);

    /* Segment 1 reused the per-channel parameter block: the parsed coding
     * arrays must still describe segment 0's per-channel layout. */
    TASK_CHECK(inst->res.seg_common == 0);
    for (int i = 0; i < 4; i++) {
        TASK_CHECK(inst->res.rice_flag[i] == 0);
        TASK_CHECK(inst->res.nsamples_part_a[i] == s.adapt_order[i]);
        TASK_CHECK(inst->res.bitalloc_part_b[i] == p.seg[0].set[i].b_width);
    }
    xll_fx_instance_destroy(inst);
    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* B2: segment 0 uses one COMMON linear parameter set (part A width 12 /
 * part B width 12, highest adaptive order 2 splits part A for every
 * channel); segment 1 declares fresh common parameters and switches to
 * Rice coding with k=3.  Adaptive + fixed channel share the frame and the
 * LSB region is nonempty. */
static void build_b2_change_rice(struct xllm_spec *s, struct xll_fx_plan *p)
{
    memset(s, 0, sizeof(*s));
    memset(p, 0, sizeof(*p));
    s->nch = 2;
    s->nsamples = 32;
    s->nseg = 2;
    s->seg_samples = 16;
    s->pcm_bits = 16;
    s->decor_enabled = 1;
    s->orig_order[0] = 1;
    s->orig_order[1] = 0;
    s->decor_coeff[0] = 9;
    s->adapt_order[0] = 2;
    s->refl_idx[0][0] = 1;
    s->refl_idx[0][1] = -3;
    s->adapt_order[1] = 0;
    s->fixed_order[1] = 3;
    s->lsb_l[0] = 2; s->lsb_adj[0] = 0;
    s->lsb_l[1] = 1; s->lsb_adj[1] = 1;

    int M[2][XLLM_MAX_SAMPLES];
    for (int ch = 0; ch < 2; ch++) {
        for (int n = 0; n < s->nsamples; n++)
            M[ch][n] = mwave(n, 29 + ch * 13, 19 + ch * 17);
        for (int n = 0; n < s->nsamples; n++)
            s->lsb_pat[ch][n] = lpat(n, ch, s->lsb_l[ch], 5);
        author_pcm(s, ch, M[ch]);
    }

    p->sn_bits = 10;
    p->fn_bits = 16;
    p->seg[0].common = 1;
    p->seg[0].set[0].code = XLL_FX_LINEAR;
    p->seg[0].set[0].a_width = 12;
    p->seg[0].set[0].b_width = 12;
    p->seg[1].reuse = 0;
    p->seg[1].common = 1;
    p->seg[1].set[0].code = XLL_FX_RICE;
    p->seg[1].set[0].b_width = 3;
}

static int bitstream_change_params_run(void)
{
    struct xllm_spec s;
    struct xll_fx_plan p;
    build_b2_change_rice(&s, &p);
    struct xllm_frame mf;
    int fail = 0;
    TASK_CHECK(xllm_build(&s, &mf) == 0);
    struct xll_fx_instance *inst = NULL;
    TASK_CHECK(xll_fx_instance_create(&inst) == 0);
    fail += verify_frame(inst, &s, &p, "B2-change-rice", 2);

    /* The final parsed block is segment 1's fresh common Rice block. */
    TASK_CHECK(inst->res.seg_common == 1);
    TASK_CHECK(inst->res.rice_flag[0] == 1);
    TASK_CHECK(inst->res.bitalloc_part_b[0] == 3);
    TASK_CHECK(inst->res.bitalloc_part_a[0] == 0);
    TASK_CHECK(inst->res.nsamples_part_a[0] == 0);
    xll_fx_instance_destroy(inst);
    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* B3: cross-segment prediction-history trap.  N=1, S=8, two segments;
 * order 2 with the hand-expanded vector q=[3309,5110].  The sample at
 * global index 8 is the first sample of segment 1 but its prediction uses
 * reconstructed history z[6],z[7] from segment 0:
 *   err8 = z[6]*5110 + z[7]*3309 = 8*5110 + 0 = 40880
 *   round16(40880) = floor((40880+32768)/65536) = 1
 * With declared z[8]=5 the transmitted residual is c[8] = 5+1 = 6; a
 * per-segment history reset would emit the raw residual 6 at sample 8. */
static void build_b3_boundary(struct xllm_spec *s, struct xll_fx_plan *p)
{
    static const int z[16] = {
        16, -8, 3, 10, 20, -12, 8, 0, 5, -4, 7, 11, -6, 9, 14, -3
    };
    memset(s, 0, sizeof(*s));
    memset(p, 0, sizeof(*p));
    s->nch = 1;
    s->nsamples = 16;
    s->nseg = 2;
    s->seg_samples = 8;
    s->pcm_bits = 16;
    s->decor_enabled = 0;
    s->orig_order[0] = 0;
    s->adapt_order[0] = 2;
    s->refl_idx[0][0] = 1;
    s->refl_idx[0][1] = 2;
    s->lsb_l[0] = 1;
    s->lsb_adj[0] = 0;
    for (int n = 0; n < 16; n++) {
        s->lsb_pat[0][n] = (n * 3) & 1;
        s->pcm[0][n] = z[n] * 2 + s->lsb_pat[0][n];
    }

    p->sn_bits = 8;
    p->fn_bits = 16;
    p->seg[0].common = 0;
    p->seg[0].set[0].code = XLL_FX_LINEAR;
    p->seg[0].set[0].a_width = 8;
    p->seg[0].set[0].b_width = 8;
    p->seg[1].reuse = 1;
}

static int bitstream_cross_segment_history_run(void)
{
    struct xllm_spec s;
    struct xll_fx_plan p;
    build_b3_boundary(&s, &p);
    struct xllm_frame mf;
    int fail = 0;
    TASK_CHECK(xllm_build(&s, &mf) == 0);
    TASK_CHECK(mf.resid[0][8] == 6);
    TASK_CHECK(mf.resid[0][9] == -4);

    struct xll_fx_instance *inst = NULL;
    TASK_CHECK(xll_fx_instance_create(&inst) == 0);
    fail += verify_frame(inst, &s, &p, "B3-boundary", 3);

    /* Hard hand-computed anchors at/after the segment boundary. */
    fail += cmp_scalar("B3-boundary", 3, 1, 0, 8,
                       "boundary_residual_c8", inst->res.resid[0][8], 6);
    fail += cmp_scalar("B3-boundary", 3, 1, 0, 8,
                       "boundary_msb_z8_continuous_history",
                       inst->res.msb_plane[0][8], 5);
    fail += cmp_scalar("B3-boundary", 3, 1, 0, 8,
                       "boundary_final_pcm8", inst->res.pcm[0][8], 10);
    fail += cmp_scalar("B3-boundary", 3, 1, 0, 9,
                       "boundary_msb_z9", inst->res.msb_plane[0][9], -4);
    fail += cmp_scalar("B3-boundary", 3, 1, 0, 9,
                       "boundary_final_pcm9", inst->res.pcm[0][9], -7);
    /* Segment-1 later samples must all follow the continuous frame history. */
    for (int n = 10; n < 16; n++)
        fail += cmp_scalar("B3-boundary", 3, 1, 0, n,
                           "seg1_continuous_msb", inst->res.msb_plane[0][n],
                           mf.msb_orig[0][n]);
    xll_fx_instance_destroy(inst);
    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* Compact distinct materials for the two-instance interleaving/reframe case.
 * variant 0/1 are the two frames of instance A (order/mapping change between
 * them); variant 2/3 are the two frames of instance B. */
static void build_compact(struct xllm_spec *s, struct xll_fx_plan *p, int v)
{
    memset(s, 0, sizeof(*s));
    memset(p, 0, sizeof(*p));
    s->nsamples = 16;
    s->nseg = 2;
    s->seg_samples = 8;
    s->pcm_bits = 16;
    p->sn_bits = 8;
    p->fn_bits = 16;
    p->seg[0].common = 0;
    p->seg[1].reuse = 1;

    int N;
    if (v == 0) { /* A1: N=2 identity mapping, adapt order 1 + fixed 1 */
        N = 2; s->nch = N; s->decor_enabled = 1;
        s->orig_order[0] = 0; s->orig_order[1] = 1;
        s->decor_coeff[0] = 7;
        s->adapt_order[0] = 1; s->refl_idx[0][0] = 2;
        s->adapt_order[1] = 0; s->fixed_order[1] = 1;
        s->lsb_l[0] = 2; s->lsb_adj[0] = 0;
        s->lsb_l[1] = 1; s->lsb_adj[1] = 1;
    } else if (v == 1) { /* A2: same instance, swapped mapping + order change */
        N = 2; s->nch = N; s->decor_enabled = 1;
        s->orig_order[0] = 1; s->orig_order[1] = 0;
        s->decor_coeff[0] = -11;
        s->adapt_order[0] = 4;
        s->refl_idx[0][0] = 1; s->refl_idx[0][1] = -3;
        s->refl_idx[0][2] = 6; s->refl_idx[0][3] = -8;
        s->adapt_order[1] = 0; s->fixed_order[1] = 3;
        s->lsb_l[0] = 2; s->lsb_adj[0] = 1;
        s->lsb_l[1] = 0; s->lsb_adj[1] = 0;
    } else if (v == 2) { /* B1: N=3 3-cycle */
        N = 3; s->nch = N; s->decor_enabled = 1;
        s->orig_order[0] = 1; s->orig_order[1] = 2; s->orig_order[2] = 0;
        s->decor_coeff[0] = -5;
        s->adapt_order[0] = 2; s->refl_idx[0][0] = 3; s->refl_idx[0][1] = -2;
        s->adapt_order[1] = 0; s->fixed_order[1] = 1;
        s->adapt_order[2] = 0;
        s->lsb_l[0] = 1; s->lsb_adj[0] = 0;
        s->lsb_l[1] = 2; s->lsb_adj[1] = 1;
        s->lsb_l[2] = 3; s->lsb_adj[2] = 0;
    } else { /* B2: N=3 different cycle, adaptive on two channels */
        N = 3; s->nch = N; s->decor_enabled = 1;
        s->orig_order[0] = 2; s->orig_order[1] = 0; s->orig_order[2] = 1;
        s->decor_coeff[0] = 12;
        s->adapt_order[0] = 3;
        s->refl_idx[0][0] = 2; s->refl_idx[0][1] = -4; s->refl_idx[0][2] = 7;
        s->adapt_order[1] = 1; s->refl_idx[1][0] = -6;
        s->adapt_order[2] = 0; s->fixed_order[2] = 2;
        s->lsb_l[0] = 3; s->lsb_adj[0] = 0;
        s->lsb_l[1] = 1; s->lsb_adj[1] = 0;
        s->lsb_l[2] = 2; s->lsb_adj[2] = 2;
    }

    int M[XLLM_MAX_CH][XLLM_MAX_SAMPLES];
    for (int ch = 0; ch < N; ch++) {
        for (int n = 0; n < s->nsamples; n++)
            M[ch][n] = mwave(n, 11 + v * 5 + ch * 7, 13 + v * 17 + ch * 11);
        for (int n = 0; n < s->nsamples; n++)
            s->lsb_pat[ch][n] = lpat(n, ch, s->lsb_l[ch], 2 + v);
        author_pcm(s, ch, M[ch]);
        p->seg[0].set[ch].code = XLL_FX_LINEAR;
    }
}

static int bitstream_interleave_reframe_run(void)
{
    int fail = 0;
    struct xllm_spec sA1, sA2, sB1, sB2;
    struct xll_fx_plan pA1, pA2, pB1, pB2;
    struct xllm_frame mf;

    build_compact(&sA1, &pA1, 0);
    build_compact(&sA2, &pA2, 1);
    build_compact(&sB1, &pB1, 2);
    build_compact(&sB2, &pB2, 3);
    TASK_CHECK(xllm_build(&sA1, &mf) == 0); plan_autowidth_linear(&sA1, &mf, &pA1);
    TASK_CHECK(xllm_build(&sA2, &mf) == 0); plan_autowidth_linear(&sA2, &mf, &pA2);
    TASK_CHECK(xllm_build(&sB1, &mf) == 0); plan_autowidth_linear(&sB1, &mf, &pB1);
    TASK_CHECK(xllm_build(&sB2, &mf) == 0); plan_autowidth_linear(&sB2, &mf, &pB2);

    struct xll_fx_instance *A = NULL, *B = NULL;
    TASK_CHECK(xll_fx_instance_create(&A) == 0);
    TASK_CHECK(xll_fx_instance_create(&B) == 0);

    /* Interleaved decoding of two independent instances/materials. */
    fail += verify_frame(A, &sA1, &pA1, "INST-A", 1);
    void *a1_parse_ptr0 = A->res.parse_msb_ptr[0];
    fail += verify_frame(B, &sB1, &pB1, "INST-B", 1);
    fail += verify_frame(A, &sA2, &pA2, "INST-A", 2); /* same instance, new frame/order/mapping */
    TASK_CHECK(A->res.parse_msb_ptr[0] == a1_parse_ptr0); /* buffers reused, pointers re-canonicalized */
    TASK_CHECK(A->res.msb_ptr_canonical[0] == 1);
    TASK_CHECK(A->res.msb_ptr_canonical[1] == 1);
    fail += verify_frame(B, &sB2, &pB2, "INST-B", 2);

    xll_fx_instance_destroy(A);
    xll_fx_instance_destroy(B);
    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* B5: every length/CRC is real (valid frame parses); corrupting either the
 * common-header CRC or the channel-set sub-header CRC must make xll_parse
 * reject the frame. */
static int bitstream_crc_closure_run(void)
{
    int fail = 0;
    struct xllm_spec s;
    struct xll_fx_plan p;
    build_b3_boundary(&s, &p);

    uint32_t good_words[2048];
    size_t sz = 0;
    int br = xll_fx_build_frame(&s, &p, (uint8_t *)good_words,
                                sizeof(good_words), &sz);
    TASK_CHECK(br == 0);
    TASK_CHECK(sz > 24);
    uint8_t *good = (uint8_t *)good_words;

    struct xll_fx_instance *ok = NULL;
    TASK_CHECK(xll_fx_instance_create(&ok) == 0);
    int rok = xll_fx_execute(ok, good, sz);
    fail += cmp_scalar("CRC-good", 1, -1, -1, -1, "valid_frame_parses", rok, 0);
    xll_fx_instance_destroy(ok);

    /* Corrupt the common header CRC low byte (last byte of the 20-byte
     * common header). */
    uint32_t bad1_words[2048];
    memcpy(bad1_words, good_words, sz);
    uint8_t *b1 = (uint8_t *)bad1_words;
    b1[XLL_FX_HEADER_BYTES - 1] ^= 0xff;
    struct xll_fx_instance *bad1 = NULL;
    TASK_CHECK(xll_fx_instance_create(&bad1) == 0);
    int rc1 = xll_fx_execute(bad1, b1, sz);
    fail += cmp_scalar("CRC-common-corrupt", 1, -1, -1, -1,
                       "common_crc_rejected", rc1 != 0, 1);
    xll_fx_instance_destroy(bad1);

    /* Locate the sub-header from its 10-bit size field at offset 20 and
     * corrupt its final CRC byte. */
    unsigned sh_field = ((unsigned)good[20] << 2) | (good[21] >> 6);
    int sh_len = (int)sh_field + 1;
    size_t sh_crc_off = (size_t)20 + sh_len - 1;
    TASK_CHECK(sh_crc_off < sz);
    uint32_t bad2_words[2048];
    memcpy(bad2_words, good_words, sz);
    uint8_t *b2 = (uint8_t *)bad2_words;
    b2[sh_crc_off] ^= 0x5a;
    struct xll_fx_instance *bad2 = NULL;
    TASK_CHECK(xll_fx_instance_create(&bad2) == 0);
    int rc2 = xll_fx_execute(bad2, b2, sz);
    fail += cmp_scalar("CRC-subheader-corrupt", 1, -1, -1, -1,
                       "subheader_crc_rejected", rc2 != 0, 1);
    xll_fx_instance_destroy(bad2);

    TASK_CHECK(fail == 0);
    return fail ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Registered cases                                                   */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"predictors", "adaptive_orders_1_2_3_8_15", predictor_adaptive_matrix_run},
    {"predictors", "fixed_orders_0_to_3_sequences", predictor_fixed_orders_run},
    {"predictors", "q16_negative_half_and_clip23", predictor_rounding_clip_run},

    {"ordering", "doc_worked_example_coeff_and_lsb", order_doc_worked_example_run},
    {"ordering", "three_ch_cycle_unpaired_tail", order_3ch_cycle_run},
    {"ordering", "four_ch_cycle_two_pairs_rice_change", order_4ch_cycle_run},
    {"ordering", "lsb_fixed_width_priority_24bit", order_lsb_fixed_priority_run},
    {"ordering", "adjust_only_and_empty_lsb_shift", order_adjust_only_run},

    {"bitstream", "two_segments_reuse_mixed_orders", bitstream_reuse_mixed_run},
    {"bitstream", "two_segments_change_linear_to_rice", bitstream_change_params_run},
    {"bitstream", "cross_segment_prediction_history", bitstream_cross_segment_history_run},
    {"bitstream", "two_instances_interleaved_reframe", bitstream_interleave_reframe_run},
    {"bitstream", "header_navi_crc_closure_corruption", bitstream_crc_closure_run},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
