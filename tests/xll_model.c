/*
 * xll_model.c - Independent integer reference model for the XLL chain.
 *
 * See xll_model.h for the boundary with the production decoder.  This file
 * implements the reconstruction mathematics from first principles with
 * explicit floor division/remainder; it does not include or call any
 * production filtering, prediction, rounding or reordering code.
 */
#include "tests/xll_model.h"

#include <string.h>
#include <limits.h>

/* The fixed reflection coefficient look-up table is a format constant and
 * is the only production header included here. */
#include "libdcadec/xll_tables.h"

int32_t xllm_floor_div_pow2(int64_t a, int b)
{
    if (b <= 0)
        return (int32_t)a;
    int64_t d = (int64_t)1 << b;
    int64_t q = a / d;          /* C division truncates towards zero */
    int64_t r = a % d;          /* remainder has the sign of a */
    if (r < 0)
        q--;                    /* convert truncation to floor */
    return (int32_t)q;
}

int32_t xllm_round_pow2(int64_t a, int b)
{
    if (b <= 0)
        return (int32_t)a;
    int64_t half = (int64_t)1 << (b - 1);
    /* floor((a + 2^(b-1)) / 2^b), with the floor expressed via q/r */
    int64_t num = a + half;
    int64_t d = (int64_t)1 << b;
    int64_t q = num / d;
    int64_t r = num % d;
    if (r < 0)
        q--;
    return (int32_t)q;
}

int32_t xllm_mul3(int32_t a, int32_t b)
{
    /* Production mul3: (a*b + 4) >> 3, i.e. round_q(a*b, 3). */
    return xllm_round_pow2((int64_t)a * (int64_t)b, 3);
}

int32_t xllm_mul16(int32_t a, int32_t b)
{
    return xllm_round_pow2((int64_t)a * (int64_t)b, 16);
}

int32_t xllm_norm16(int64_t a)
{
    return xllm_round_pow2(a, 16);
}

int32_t xllm_clip23(int32_t a)
{
    if (a < -8388608)   /* -(1 << 23) */
        return -8388608;
    if (a > 8388607)    /* (1 << 23) - 1 */
        return 8388607;
    return a;
}

int xllm_refl_value(int transmission_index)
{
    int k = transmission_index;
    if (k == -128)
        return 0; /* illegal in a stream; callers validate */
    if (k < 0)
        return -(int)refl_coeff_table[-k];
    return (int)refl_coeff_table[k];
}

void xllm_reflection_to_coeffs(const int *rc, int order, int *coeff)
{
    int oldv[XLLM_MAX_ORDER];
    int newv[XLLM_MAX_ORDER];

    for (int stage = 0; stage < order; stage++) {
        if (stage == 0) {
            /* First reflection coefficient is the first direct coefficient. */
            oldv[0] = rc[0];
            coeff[0] = rc[0];
            continue;
        }

        /*
         * Complete vector update for stage `stage': the previous vector has
         * length `stage'; every new coefficient is computed from the OLD
         * vector only (separate newv), with the reflected reversed term.
         * This is the same Levinson step as the production paired loop but
         * written as a straightforward full-vector recurrence.
         */
        for (int k = 0; k < stage; k++) {
            int reversed = oldv[stage - 1 - k];
            newv[k] = oldv[k] + xllm_mul16(rc[stage], reversed);
        }
        newv[stage] = rc[stage];

        memcpy(oldv, newv, (size_t)(stage + 1) * sizeof(int));
        memcpy(coeff, newv, (size_t)(stage + 1) * sizeof(int));
    }
}

void xllm_adaptive_decode(const int *c, int nsamples, int order,
                          const int *q, int *z)
{
    for (int n = 0; n < nsamples; n++)
        z[n] = c[n];

    for (int n = order; n < nsamples; n++) {
        int64_t err = 0;
        for (int k = 0; k < order; k++)
            err += (int64_t)z[n - order + k] * q[order - 1 - k];
        int32_t prediction = xllm_clip23(xllm_norm16(err));
        z[n] = c[n] - prediction;
    }
}

void xllm_adaptive_encode(const int *z, int nsamples, int order,
                          const int *q, int *c)
{
    /* The first `order' samples are the raw starting values. */
    for (int n = 0; n < order && n < nsamples; n++)
        c[n] = z[n];

    for (int n = order; n < nsamples; n++) {
        int64_t err = 0;
        for (int k = 0; k < order; k++)
            err += (int64_t)z[n - order + k] * q[order - 1 - k];
        /*
         * The prediction rounding/clamp is its own stage; the residual is
         * defined so the decode correction recovers z exactly.
         */
        int32_t prediction = xllm_clip23(xllm_norm16(err));
        c[n] = z[n] + prediction;
    }
}

void xllm_fixed_decode(const int *c, int nsamples, int order, int *z)
{
    memcpy(z, c, (size_t)nsamples * sizeof(int));
    for (int pass = 0; pass < order; pass++)
        for (int n = 1; n < nsamples; n++)
            z[n] += z[n - 1];
}

void xllm_fixed_encode(const int *z, int nsamples, int order, int *c)
{
    memcpy(c, z, (size_t)nsamples * sizeof(int));
    /* Inverse of one forward cumulative pass is a backward difference;
     * descending order keeps each difference reading the pre-pass value. */
    for (int pass = 0; pass < order; pass++)
        for (int n = nsamples - 1; n >= 1; n--)
            c[n] -= c[n - 1];
}

int xllm_lsb_shift(int nscalablelsbs, int bit_width_adjust,
                   int fixed_lsb_width)
{
    int adj = bit_width_adjust;
    int shift = nscalablelsbs;

    if (fixed_lsb_width)
        shift = fixed_lsb_width;            /* common width has priority */
    else if (shift && adj)
        shift += adj - 1;
    else
        shift += adj;

    return shift;
}

unsigned xllm_zigzag_encode(int v)
{
    if (v >= 0)
        return (unsigned)(2 * v);
    return (unsigned)(-2 * v - 1);
}

int xllm_zigzag_decode(unsigned v)
{
    return (int)((v >> 1) ^ (0u - (v & 1u)));
}

int xllm_linear_width_for(int max_abs)
{
    if (max_abs < 0)
        max_abs = -max_abs;
    unsigned code = xllm_zigzag_encode(max_abs);
    int bits = 1;
    while ((1u << bits) <= code && bits < 31)
        bits++;
    return bits;
}

static int pcm_min(int bits)
{
    return bits == 24 ? -8388608 : -32768;
}

static int pcm_max(int bits)
{
    return bits == 24 ? 8388607 : 32767;
}

int xllm_build(const struct xllm_spec *s, struct xllm_frame *f)
{
    if (!s || !f)
        return -1;
    memset(f, 0, sizeof(*f));
    f->spec = s;

    int N = s->nch;
    int NS = s->nsamples;

    if (N < 1 || N > XLLM_MAX_CH)
        return -2;
    if (NS < 1 || NS > XLLM_MAX_SAMPLES)
        return -3;
    if (s->pcm_bits != 16 && s->pcm_bits != 24)
        return -4;
    if (s->nseg < 1 || s->seg_samples < 1 || NS != s->nseg * s->seg_samples)
        return -5;
    if (s->fixed_lsb_width < 0 || s->fixed_lsb_width > 15)
        return -6;
    if (s->decor_enabled && N < 2)
        return -7;

    /* orig_order must be a permutation of [0,N). */
    int seen[XLLM_MAX_CH];
    memset(seen, 0, sizeof(seen));
    for (int i = 0; i < N; i++) {
        int o = s->orig_order[i];
        if (o < 0 || o >= N || seen[o])
            return -8;
        seen[o] = 1;
    }

    for (int ch = 0; ch < N; ch++) {
        int L = s->lsb_l[ch];
        int A = s->lsb_adj[ch];
        if (L < 0 || L > 15 || A < 0 || A > 15)
            return -9;
        if (s->adapt_order[ch] < 0 || s->adapt_order[ch] > XLLM_MAX_ORDER)
            return -10;
        if (s->adapt_order[ch] > s->seg_samples)
            return -11; /* parser rejects order > nsegsamples */
        if (s->fixed_order[ch] < 0 || s->fixed_order[ch] > 3)
            return -12;
        if (s->pcm[ch][0] < pcm_min(s->pcm_bits) ||
            s->pcm[ch][0] > pcm_max(s->pcm_bits))
            return -13;

        for (int n = 0; n < NS; n++) {
            int x = s->pcm[ch][n];
            if (x < pcm_min(s->pcm_bits) || x > pcm_max(s->pcm_bits))
                return -13;

            int l = s->lsb_pat[ch][n];
            if (L > 0) {
                if (l < 0 || l >= (1 << L))
                    return -14;
            } else {
                l = 0;
            }
            f->lsb[ch][n] = l;
        }
    }

    /* Stage 1: invert MSB/LSB assembly on the declared original-order PCM. */
    for (int ch = 0; ch < N; ch++) {
        int L = s->lsb_l[ch];
        int A = s->lsb_adj[ch];
        int W = s->fixed_lsb_width;
        int S = xllm_lsb_shift(L, A, W);
        f->shift[ch] = S;
        if (S < 0 || S > 30)
            return -15;

        int64_t den = S == 0 ? 1 : (int64_t)1 << S;
        for (int n = 0; n < NS; n++) {
            int64_t x = s->pcm[ch][n];
            int64_t l = f->lsb[ch][n];
            int64_t num = x - (l << A);

            int64_t q = num / den;
            int64_t r = num % den;
            if (r != 0)
                return -16; /* declared split is not exact for these params */
            int32_t M = (int32_t)q;
            f->msb_orig[ch][n] = M;

            /* Independent forward re-assembly check (same integer formula). */
            int64_t rebuilt = (int64_t)M * den + (l << A);
            f->rebuilt_pcm[ch][n] = (int)rebuilt;
            if (rebuilt != x)
                return -17;
        }
    }

    /* Stage 2: undo the original-order permutation -> coding slots. */
    for (int i = 0; i < N; i++) {
        int ch = s->orig_order[i];
        for (int n = 0; n < NS; n++)
            f->w_coding[i][n] = f->msb_orig[ch][n];
    }

    /* Stage 3: undo pairwise decorrelation in coding domain. */
    if (s->decor_enabled) {
        for (int p = 0; p < N / 2; p++) {
            int coeff = s->decor_coeff[p];
            if (coeff < -64 || coeff > 63)
                return -18;
            int src = p * 2;
            int dst = p * 2 + 1;
            for (int n = 0; n < NS; n++) {
                int src_z = f->w_coding[src][n]; /* src passes unchanged */
                int rounded = xllm_mul3(src_z, coeff);
                f->z_coding[src][n] = src_z;
                f->z_coding[dst][n] = f->w_coding[dst][n] - rounded;
            }
        }
        for (int i = (N / 2) * 2; i < N; i++)
            for (int n = 0; n < NS; n++)
                f->z_coding[i][n] = f->w_coding[i][n]; /* unpaired tail */
    } else {
        for (int i = 0; i < N; i++)
            for (int n = 0; n < NS; n++)
                f->z_coding[i][n] = f->w_coding[i][n];
    }

    /* Stage 4: undo prediction per coding channel. */
    for (int i = 0; i < N; i++) {
        int o = s->adapt_order[i];
        if (o > 0) {
            for (int j = 0; j < o; j++) {
                int k = s->refl_idx[i][j];
                if (k < -127 || k > 127)
                    return -19;
                f->rc[i][j] = xllm_refl_value(k);
            }
            xllm_reflection_to_coeffs(f->rc[i], o, f->coeff[i]);
            xllm_adaptive_encode(f->z_coding[i], NS, o,
                                 f->coeff[i], f->resid[i]);
        } else {
            int p = s->fixed_order[i];
            if (p > 0)
                xllm_fixed_encode(f->z_coding[i], NS, p, f->resid[i]);
            else
                memcpy(f->resid[i], f->z_coding[i], (size_t)NS * sizeof(int));
        }

        int mx = 0;
        for (int n = 0; n < NS; n++) {
            int v = f->resid[i][n] < 0 ? -f->resid[i][n] : f->resid[i][n];
            if (v > mx)
                mx = v;
        }
        f->max_abs_resid[i] = mx;
    }

    return 0;
}
