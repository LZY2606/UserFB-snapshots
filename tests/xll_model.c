/*
 * Independent integer reference model for DTS-HD XLL reconstruction.
 * See xll_model.h for the boundary between this model and the production
 * filter: the model never calls production norm/mul/clip/reflection/
 * prediction/reorder routines.  Only the format's fixed constant tables are
 * shared.
 */

#include "xll_model.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Explicit integer arithmetic: quotient and remainder are named,     */
/* floor division works for negative dividends.                       */
/* ------------------------------------------------------------------ */

int64_t xmd_floor_div_pow2(int64_t a, int bits)
{
    int64_t divisor = INT64_C(1) << bits;
    int64_t quotient = a / divisor;
    int64_t remainder = a % divisor;      /* C remainder keeps dividend sign */
    if (remainder != 0 && a < 0)
        quotient--;
    return quotient;
}

int xmd_round_shift(int64_t a, int bits)
{
    if (bits <= 0)
        return (int)a;
    /* floor((a + 2^(bits-1)) / 2^bits), including negative a */
    return (int)xmd_floor_div_pow2(a + (INT64_C(1) << (bits - 1)), bits);
}

int xmd_mul_q16(int a, int b)
{
    return xmd_round_shift((int64_t)a * b, 16);
}

int xmd_mul_q3(int a, int b)
{
    return xmd_round_shift((int64_t)a * b, 3);
}

int xmd_clip23(int v)
{
    if (v < XMD_CLIP23_MIN)
        return XMD_CLIP23_MIN;
    if (v > XMD_CLIP23_MAX)
        return XMD_CLIP23_MAX;
    return v;
}

/* ------------------------------------------------------------------ */
/* Reflection coefficients and Levinson-Durbin expansion.  The whole  */
/* coefficient vector is rebuilt from scratch at every stage instead  */
/* of the production in-place pairwise update.                        */
/* ------------------------------------------------------------------ */

int xmd_reflection_coeff(int index)
{
    if (index <= -128 || index >= 128)
        return 0;
    int magnitude = (int)refl_coeff_table[index < 0 ? -index : index];
    return index < 0 ? -magnitude : magnitude;
}

void xmd_refl_to_direct(const int *refl_index, int order, int coeff[XMD_MAX_ORDER])
{
    int current[XMD_MAX_ORDER] = { 0 };
    for (int stage = 0; stage < order; stage++) {
        int rc = xmd_reflection_coeff(refl_index[stage]);
        int next[XMD_MAX_ORDER] = { 0 };
        for (int i = 0; i < stage; i++) {
            /* Full-vector update: every entry reads the previous vector. */
            next[i] = current[i] + xmd_mul_q16(rc, current[stage - 1 - i]);
        }
        next[stage] = rc;
        memcpy(current, next, sizeof(next));
    }
    memcpy(coeff, current, sizeof(int) * (size_t)order);
}

/* ------------------------------------------------------------------ */
/* Adaptive prediction.  Q16 rounding and 23-bit clipping are two     */
/* distinct steps; the normed value is exposed for the hand checks.   */
/* ------------------------------------------------------------------ */

int xmd_adapt_predict_step(const int *history, int order, const int *coeff,
                           int *normed_out)
{
    int64_t weighted_sum = 0;
    for (int k = 0; k < order; k++)
        weighted_sum += (int64_t)history[k] * coeff[order - 1 - k];
    int normed = xmd_round_shift(weighted_sum, 16);
    if (normed_out)
        *normed_out = normed;
    return xmd_clip23(normed);
}

void xmd_adapt_decode(const int *resid, int n, int order, const int *coeff,
                      int *out, int *norm_trace)
{
    for (int i = 0; i < order; i++)
        out[i] = resid[i];                 /* raw starting values */
    if (norm_trace)
        memset(norm_trace, 0, sizeof(int) * (size_t)n);
    for (int j = 0; j < n - order; j++) {
        int normed = 0;
        int prediction = xmd_adapt_predict_step(out + j, order, coeff, &normed);
        if (norm_trace)
            norm_trace[j + order] = normed;
        /* The XLL adaptive filter subtracts the prediction: a transmitted
         * residual equals sample plus prediction, so reconstruction is
         * sample = residual - prediction.  This sign is opposite to the
         * fixed-predictor cumulative-sum path and must not be flipped. */
        out[j + order] = resid[j + order] - prediction;
    }
}

void xmd_adapt_encode(const int *target, int n, int order, const int *coeff,
                      int *resid)
{
    for (int i = 0; i < order; i++)
        resid[i] = target[i];              /* starting values transmit as-is */
    for (int j = 0; j < n - order; j++) {
        /* History is the already reconstructed sequence; for a lossless
         * frame that is exactly the target prefix. */
        int prediction = xmd_adapt_predict_step(target + j, order, coeff, NULL);
        resid[j + order] = target[j + order] + prediction;
    }
}

/* ------------------------------------------------------------------ */
/* Fixed prediction: order cumulative-sum passes and their inverse.    */
/* ------------------------------------------------------------------ */

void xmd_fixed_decode(const int *resid, int n, int fixed_order, int *out)
{
    memcpy(out, resid, sizeof(int) * (size_t)n);
    for (int pass = 0; pass < fixed_order; pass++)
        for (int k = 1; k < n; k++)
            out[k] += out[k - 1];
}

void xmd_fixed_encode(const int *target, int n, int fixed_order, int *resid)
{
    memcpy(resid, target, sizeof(int) * (size_t)n);
    for (int pass = 0; pass < fixed_order; pass++)
        for (int k = n - 1; k > 0; k--)
            resid[k] -= resid[k - 1];
}

/* ------------------------------------------------------------------ */
/* Pairwise channel decorrelation.  Each mul3 keeps its own rounding;  */
/* the rounding is never folded into the prediction path.             */
/* ------------------------------------------------------------------ */

void xmd_decor_decode(int planes[XMD_MAX_CH][XMD_MAX_SAMPLES], int nchannels,
                      int nsamples, const int *coeff)
{
    for (int pair = 0; pair < nchannels / 2; pair++) {
        int c = coeff[pair];
        if (!c)
            continue;
        int *src = planes[pair * 2 + 0];
        int *dst = planes[pair * 2 + 1];
        for (int n = 0; n < nsamples; n++)
            dst[n] += xmd_mul_q3(src[n], c);
    }
}

void xmd_decor_encode(int planes[XMD_MAX_CH][XMD_MAX_SAMPLES], int nchannels,
                      int nsamples, const int *coeff)
{
    for (int pair = 0; pair < nchannels / 2; pair++) {
        int c = coeff[pair];
        if (!c)
            continue;
        int *src = planes[pair * 2 + 0];
        int *dst = planes[pair * 2 + 1];
        for (int n = 0; n < nsamples; n++)
            dst[n] -= xmd_mul_q3(src[n], c);
    }
}

/* ------------------------------------------------------------------ */
/* MSB/LSB split and assembly rules.                                   */
/* ------------------------------------------------------------------ */

int xmd_lsb_shift(int fixed_lsb_width, int nscalablelsbs, int bit_width_adjust)
{
    if (fixed_lsb_width)
        return fixed_lsb_width;
    if (nscalablelsbs && bit_width_adjust)
        return nscalablelsbs + bit_width_adjust - 1;
    return nscalablelsbs + bit_width_adjust;
}

int xmd_split_channel(const int *pcm, int n, int shift, int nscalablelsbs,
                      int bit_width_adjust, int *msb, int *lsb)
{
    int modulus = 1 << shift;
    int lsb_limit = 1 << nscalablelsbs;
    for (int i = 0; i < n; i++) {
        /* Floor decomposition x = q * 2^shift + r, 0 <= r < 2^shift, which
         * stays well defined for negative PCM values. */
        int64_t q = xmd_floor_div_pow2(pcm[i], shift);
        int r = (int)(pcm[i] - q * modulus);
        int low = 0;
        if (nscalablelsbs > 0) {
            low = bit_width_adjust ? r >> bit_width_adjust : r;
            if (low < 0 || low >= lsb_limit)
                return -1;
            /* The discarded authoring bits must be zero. */
            if (r != low << bit_width_adjust)
                return -1;
        } else if (r != 0) {
            /* Shift-only channel: every discarded low bit must be zero. */
            return -1;
        }
        msb[i] = (int)q;
        lsb[i] = low;
        /* Re-run the exact production assembly expression and demand an
         * exact round trip, including the one-bit overlap case where both
         * scalable LSBs and bit_width_adjust are present. */
        int reassembled = msb[i] * modulus + (lsb[i] << bit_width_adjust);
        if (reassembled != pcm[i])
            return -1;
    }
    return 0;
}

void xmd_assemble_channel(int *msb, const int *lsb, int n, int shift,
                          int nscalablelsbs, int bit_width_adjust)
{
    if (shift == 0)
        return;
    for (int i = 0; i < n; i++) {
        int value = msb[i] * (1 << shift);
        if (nscalablelsbs > 0)
            value += lsb[i] << bit_width_adjust;
        msb[i] = value;
    }
}

/* ------------------------------------------------------------------ */

unsigned xmd_zigzag(int v)
{
    return v >= 0 ? (unsigned)(2 * v) : (unsigned)(-2 * v - 1);
}

int xmd_linear_signed_width(int v)
{
    unsigned z = xmd_zigzag(v);
    if (z == 0)
        return 0;
    int width = 1;
    while (z >= (1u << width))
        width++;
    return width;
}

int xmd_expect(long long got, long long want, const char *what,
               const struct xmd_ctx *ctx)
{
    if (got == want)
        return 1;
    fprintf(stderr,
            "XMD FAIL instance=%s frame=%d seg=%d ch=%d sample=%d %s "
            "got=%lld want=%lld\n",
            ctx->instance ? ctx->instance : "?", ctx->frame, ctx->seg,
            ctx->ch, ctx->sample, what ? what : "?", got, want);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Full backwards construction and independent forward reconstruction. */
/* ------------------------------------------------------------------ */

static int valid_permutation(const int *order, int n)
{
    int seen[XMD_MAX_CH] = { 0 };
    for (int i = 0; i < n; i++) {
        if (order[i] < 0 || order[i] >= n || seen[order[i]])
            return 0;
        seen[order[i]] = 1;
    }
    return 1;
}

int xmd_model_build(const struct xmd_frame_cfg *cfg, struct xmd_frame_model *m)
{
    memset(m, 0, sizeof(*m));

    int nch = cfg->nchannels;
    int ns = cfg->nsamples;
    if (nch < 1 || nch > XMD_MAX_CH || ns < 1 || ns > XMD_MAX_SAMPLES)
        return -1;

    if (cfg->decor_enabled && !valid_permutation(cfg->orig_order, nch))
        return -1;

    int pcm_limit = 1 << (cfg->pcm_bits - 1);
    for (int ch = 0; ch < nch; ch++) {
        const struct xmd_predictor *p = &cfg->pred[ch];
        if (p->adapt_order < 0 || p->adapt_order > XMD_MAX_ORDER ||
            p->adapt_order > ns || p->fixed_order < 0 || p->fixed_order > 3)
            return -1;
        for (int j = 0; j < p->adapt_order; j++)
            if (p->refl_index[j] <= -128 || p->refl_index[j] >= 128)
                return -1;
        for (int n = 0; n < ns; n++) {
            if (cfg->pcm[ch][n] <= -pcm_limit || cfg->pcm[ch][n] >= pcm_limit)
                return -1;
        }
    }

    /* Stage 1: split MSB/LSB per original channel. */
    for (int ch = 0; ch < nch; ch++) {
        m->shift[ch] = xmd_lsb_shift(cfg->fixed_lsb_width,
                                     cfg->lsb[ch].nscalablelsbs,
                                     cfg->lsb[ch].bit_width_adjust);
        if (m->shift[ch] < 0 || m->shift[ch] > 15)
            return -1;
        if (xmd_split_channel(cfg->pcm[ch], ns, m->shift[ch],
                              cfg->lsb[ch].nscalablelsbs,
                              cfg->lsb[ch].bit_width_adjust,
                              m->msb_orig[ch], m->lsb[ch]) < 0)
            return -1;
    }

    /* Stage 2: original domain -> coding domain via the inverse pointer
     * permutation (production does msb[orig_order[i]] = tmp[i]). */
    for (int i = 0; i < nch; i++) {
        int from = cfg->decor_enabled ? cfg->orig_order[i] : i;
        memcpy(m->msb_coding[i], m->msb_orig[from], sizeof(int) * (size_t)ns);
    }

    /* Stage 3: inverse decorrelation, keeping its rounding isolated. */
    if (cfg->decor_enabled)
        xmd_decor_encode(m->msb_coding, nch, ns, cfg->decor_coeff);

    /* Stage 4: inverse prediction, one channel at a time.  The normed
     * (pre-clip) prediction is captured through an independent decode so the
     * Q16 half-grid and the 23-bit limit stay separately observable. */
    for (int i = 0; i < nch; i++) {
        const struct xmd_predictor *p = &cfg->pred[i];
        if (p->adapt_order > 0) {
            xmd_refl_to_direct(p->refl_index, p->adapt_order, m->direct_coeff[i]);
            xmd_adapt_encode(m->msb_coding[i], ns, p->adapt_order,
                             m->direct_coeff[i], m->resid[i]);
            int decoded[XMD_MAX_SAMPLES];
            xmd_adapt_decode(m->resid[i], ns, p->adapt_order, m->direct_coeff[i],
                             decoded, m->norm_before_clip[i]);
            for (int n = 0; n < ns; n++)
                if (decoded[n] != m->msb_coding[i][n])
                    return -1;
        } else {
            xmd_fixed_encode(m->msb_coding[i], ns, p->fixed_order, m->resid[i]);
        }
    }

    /* Self-consistency: the independent forward path must reproduce the
     * declared PCM exactly, and the pre-clip trace is captured here. */
    int check[XMD_MAX_CH][XMD_MAX_SAMPLES];
    if (xmd_model_reconstruct(cfg, m, check) < 0)
        return -1;
    for (int ch = 0; ch < nch; ch++)
        for (int n = 0; n < ns; n++)
            if (check[ch][n] != cfg->pcm[ch][n])
                return -1;
    return 0;
}

int xmd_model_reconstruct(const struct xmd_frame_cfg *cfg,
                          const struct xmd_frame_model *m,
                          int pcm_out[XMD_MAX_CH][XMD_MAX_SAMPLES])
{
    int nch = cfg->nchannels;
    int ns = cfg->nsamples;
    int planes[XMD_MAX_CH][XMD_MAX_SAMPLES];
    memset(planes, 0, sizeof(planes));

    /* Prediction in the coding domain. */
    for (int i = 0; i < nch; i++) {
        const struct xmd_predictor *p = &cfg->pred[i];
        if (p->adapt_order > 0) {
            int coeff[XMD_MAX_ORDER];
            xmd_refl_to_direct(p->refl_index, p->adapt_order, coeff);
            xmd_adapt_decode(m->resid[i], ns, p->adapt_order, coeff,
                             planes[i], NULL);
        } else {
            xmd_fixed_decode(m->resid[i], ns, p->fixed_order, planes[i]);
        }
    }

    /* Decorrelation happens before the original channel order is restored. */
    if (cfg->decor_enabled)
        xmd_decor_decode(planes, nch, ns, cfg->decor_coeff);

    int msb_orig[XMD_MAX_CH][XMD_MAX_SAMPLES];
    for (int i = 0; i < nch; i++) {
        int to = cfg->decor_enabled ? cfg->orig_order[i] : i;
        memcpy(msb_orig[to], planes[i], sizeof(int) * (size_t)ns);
    }

    /* LSBs belong to the original channel slots. */
    for (int ch = 0; ch < nch; ch++) {
        int work[XMD_MAX_SAMPLES];
        memcpy(work, msb_orig[ch], sizeof(work));
        xmd_assemble_channel(work, m->lsb[ch], ns, m->shift[ch],
                             cfg->lsb[ch].nscalablelsbs,
                             cfg->lsb[ch].bit_width_adjust);
        memcpy(pcm_out[ch], work, sizeof(work));
    }
    return 0;
}
