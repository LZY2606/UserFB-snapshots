/**
 * Aften: A/52 audio encoder - AC-3 high-frequency coupling
 *
 * See coupling.h for the scope.  The coordinate and exponent conventions
 * implemented here follow ATSC A/52:2018 sections 5.3.3, 5.4.3, 7.4 and
 * 7.5 and are matched against the bundled liba52 decoder parser.
 */

#include <stdint.h>
#include <stdlib.h>
#include <math.h>
#include <limits.h>

/* Use the bundled A/52 decoder's spec bit-allocation for the coupling
 * BAP so the quantized coupling mantissas line up exactly with what the
 * reference decoder consumes.  The decoder headers share the A52_H guard
 * with libaften's a52.h, so include them first and release the guard. */
#include "vendor/a52dec/include/a52.h"
#include "vendor/a52dec/liba52/a52_internal.h"
#undef A52_H

#include "coupling.h"

/* Coupling coordinate reconstruction grid, matching the decoder:
 *   mstrcplco field m  -> master offset 3*m
 *   cplcoexp e (e<15), cplcomant c:
 *       coord = ((c | 0x10) << 13) * 2^(-(e + 3*m + 15))
 *   e == 15:
 *       coord = (c << 14)            * 2^(-(15 + 3*m + 15))
 * The e==15,c==0 encoding is an exact zero coordinate. */
static double
cpl_coord_value(int mstr_code, int cplcoexp, int cplcomant)
{
    int k = cplcoexp + 3 * mstr_code;
    double mant;
    if (cplcoexp == 15)
        mant = (double)(cplcomant << 14);
    else
        mant = (double)((cplcomant | 0x10) << 13);
    return ldexp(mant, -(k + 15));
}

int
coupling_validate_params(const AftenContext *s)
{
    if (!s->params.use_coupling)
        return 0;

    if (s->mode != AFTEN_ENCODE)
        return -1;
    /* ordinary stereo, no LFE */
    if (s->channels != 2 || s->acmod != A52_ACMOD_STEREO || s->lfe != 0)
        return -1;
    /* 44.1 or 48 kHz only (32 kHz uses halfrate tables) */
    if (s->samplerate != 44100 && s->samplerate != 48000)
        return -1;
    /* CBR 128/192/256 kbps (bitrate 0 resolves to the stereo default 192) */
    if (s->params.encoding_mode != AFTEN_ENC_MODE_CBR)
        return -1;
    if (s->params.bitrate != 0 && s->params.bitrate != 128 &&
        s->params.bitrate != 192 && s->params.bitrate != 256)
        return -1;
    /* fixed full bandwidth code */
    if (s->params.bwcode != 60)
        return -1;
    /* long blocks only */
    if (s->params.use_block_switching)
        return -1;
    /* frequency code ranges */
    if (s->params.cplbegf < 0 || s->params.cplbegf > 6)
        return -1;
    if (s->params.cplendf < s->params.cplbegf || s->params.cplendf > 15)
        return -1;

    return 0;
}

void
coupling_setup_frame(A52Context *ctx, A52Frame *f)
{
    int beg, end, nsub, nbnd, k, pos, b;

    f->cpl_enabled = ctx->params.use_coupling ? 1 : 0;
    if (!f->cpl_enabled)
        return;

    beg = ctx->params.cplbegf;
    end = ctx->params.cplendf;

    f->cpl_begf = beg;
    f->cpl_endf = end;
    f->cpl_start = beg * 12 + 37;   /* cplstrtmant */
    f->cpl_end   = end * 12 + 73;  /* cplendmant (exclusive) */
    f->cpl_nsub  = (f->cpl_end - f->cpl_start) / 12; /* end + 3 - beg */
    f->cpl_nbnd  = (f->cpl_nsub + 1) / 2;           /* pair subbands */

    /* Pair adjacent 12-bin subbands: merge flag k (between subband k and
     * k+1, packed LSB-first as the decoder consumes it) is set for even k,
     * so bands are (0,1),(2,3),... with an odd final subband alone. */
    f->cpl_bndstrc = 0;
    for (k = 0; k < f->cpl_nsub - 1; k++) {
        if ((k & 1) == 0)
            f->cpl_bndstrc |= (1u << k);
    }

    b = 0;
    pos = f->cpl_start;
    for (k = 0; k < f->cpl_nsub; k += 2) {
        int nsub_band = (k + 1 < f->cpl_nsub) ? 2 : 1;
        f->cpl_bnd_start[b] = pos;
        f->cpl_bnd_len[b] = 12 * nsub_band;
        pos += 12 * nsub_band;
        b++;
    }

    /* Number of rematrixing flag bits the decoder reads in block 0 when
     * coupling is active: the do/while loop reads one flag per rematrix
     * boundary below cplstrtmant plus the boundary equal to the start. */
    {
        static const int remat_band_end[4] = { 25, 37, 61, 253 };
        int nflags = 1;
        for (k = 0; k < 4; k++) {
            if (remat_band_end[k] < f->cpl_start)
                nflags++;
            else
                break;
        }
        f->cpl_remat_bits = nflags;
    }

    f->cpl_exp_bits = 0;
    f->cpl_syntax_bits = 0;
}

/* Extract raw exponents from the common spectrum using the same rule as
 * the channel exponent extraction. */
static void
coupling_extract_exponents(A52Block *b, int start, int end)
{
    int i;
    for (i = start; i < end; i++) {
        uint32_t v = (uint32_t)AFT_FABS(b->cpl_coef[i] * FCONST(16777216.0));
        int e = (v == 0) ? 24 : (23 - log2i(v));
        b->cpl_exp[i] = (uint8_t)CLIP(e, 0, 24);
    }
}

/* Encode the coupling exponents for one block.  Tries EXP_D15/D25/D45
 * and keeps the strategy with the smallest exponent reconstruction error
 * among the strategies allowed by the bitrate budget (D15 costs 510 syntax
 * bits/block for a full 216-bin range and does not fit a 128 kbps frame
 * alongside the fixed coupling syntax).
 * Returns the number of syntax bits (cplexpstr + cplabsexp + groups). */
static int
coupling_encode_exponents(A52Frame *f, A52Block *b, int rate_kbps)
{
    const int N = f->cpl_end - f->cpl_start;
    int s, q, t, i;
    int best_s = 1, best_err = INT_MAX, best_ng = 0, best_nib = 0;
    uint8_t best_exp[256];
    uint8_t best_grp[72];

    /* 128 kbps: D45 only.  192 kbps: D25/D45.  256 kbps and above: all. */
    int min_strategy = (rate_kbps <= 128) ? 3 : (rate_kbps <= 192 ? 2 : 1);

    memset(best_exp, 0, sizeof(best_exp));
    memset(best_grp, 0, sizeof(best_grp));

    for (s = min_strategy; s <= 3; s++) {
        int g = 3 << (s - 1);          /* coefficients per group code: 3/6/12 */
        int rep = g / 3;              /* repeated exponent level per delta */
        int ng = N / g;
        int nlev = 3 * ng;
        uint8_t lv[216];
        uint8_t grp[72];
        uint8_t expanded[256];
        int base, nib, err;

        for (q = 0; q < ng; q++) {
            for (t = 0; t < 3; t++) {
                int bin0 = q * g + t * rep;
                int mn = 24, j;
                for (j = 0; j < rep; j++)
                    mn = MIN(mn, b->cpl_exp[f->cpl_start + bin0 + j]);
                lv[q * 3 + t] = (uint8_t)mn;
            }
        }

        /* Constrain adjacent exponent differences to the [-2,+2] delta
         * range, same two-pass clamp as the channel encoder. */
        for (i = 1; i < nlev; i++)
            lv[i] = MIN(lv[i], lv[i - 1] + 2);
        for (i = nlev - 2; i >= 0; i--)
            lv[i] = MIN(lv[i], lv[i + 1] + 2);

        /* cplabsexp is transmitted as a 4-bit nibble and decoded as
         * 2*nibble; pick the largest even base not above the first level. */
        base = lv[0] & ~1;
        nib = base >> 1;

        for (q = 0; q < ng; q++) {
            int code = 0;
            for (t = 0; t < 3; t++) {
                int idx = q * 3 + t;
                int prev = (q == 0 && t == 0) ? base : lv[idx - 1];
                int d = lv[idx] - prev;
                int digit = CLIP(d + 2, 0, 4);
                code = code * 5 + digit;
            }
            grp[q] = (uint8_t)code;
        }

        err = 0;
        memset(expanded, 0, sizeof(expanded));
        for (q = 0; q < ng; q++) {
            for (t = 0; t < 3; t++) {
                int val = lv[q * 3 + t];
                for (i = 0; i < rep; i++) {
                    int gi = f->cpl_start + q * g + t * rep + i;
                    int diff = (int)b->cpl_exp[gi] - val;
                    expanded[gi] = (uint8_t)val;
                    err += diff * diff;
                }
            }
        }

        if (err < best_err) {
            best_err = err;
            best_s = s;
            best_ng = ng;
            best_nib = nib;
            memcpy(best_exp, expanded, sizeof(best_exp));
            memcpy(best_grp, grp, sizeof(grp));
        }
    }

    b->cpl_strategy = (uint8_t)best_s;
    b->cpl_absexp = (uint8_t)best_nib;
    b->cpl_ngrp = best_ng;
    memcpy(b->cpl_grp, best_grp, sizeof(b->cpl_grp));
    memcpy(b->cpl_exp, best_exp, sizeof(b->cpl_exp));

    /* D15 -> fgaincod 3 (fast gain 512), D25 -> 2 (384), D45 -> 1 (256),
     * matching start_bit_allocation() for channel exponent strategies. */
    b->cpl_fgaincod = 4 - best_s;
    b->cpl_write_snr = 1;

    return 2 + 4 + 7 * best_ng;
}

/* Quantize target band coordinates into the transmittable field grid for
 * one channel, choosing the per-channel master offset code that minimizes
 * the total relative coordinate error across all bands. */
static void
coupling_encode_coords(A52Block *b, int ch, const double *target, int nbnd)
{
    int m, k;
    int best_m = 0;
    double best_err = 1e100;
    uint8_t best_e[A52_CPL_MAX_BND], best_c[A52_CPL_MAX_BND];

    for (m = 0; m < 4; m++) {
        uint8_t te[A52_CPL_MAX_BND], tc[A52_CPL_MAX_BND];
        double err = 0.0;
        for (k = 0; k < nbnd; k++) {
            double x = target[k];
            int e = 15, c = 0;
            double best_diff = 1e100;
            if (x > 1e-12) {
                int ee, cc;
                for (ee = 0; ee < 16; ee++) {
                    for (cc = 0; cc < 16; cc++) {
                        double v = cpl_coord_value(m, ee, cc);
                        double d = fabs(v - x);
                        if (d < best_diff) {
                            best_diff = d;
                            e = ee;
                            c = cc;
                        }
                    }
                }
                err += best_diff / x;
            }
            te[k] = (uint8_t)e;
            tc[k] = (uint8_t)c;
        }
        if (err < best_err) {
            best_err = err;
            best_m = m;
            memcpy(best_e, te, sizeof(te));
            memcpy(best_c, tc, sizeof(tc));
        }
    }

    b->cpl_mstr[ch] = (uint8_t)best_m;
    b->cpl_cplcoe[ch] = 1;
    for (k = 0; k < nbnd; k++) {
        b->cpl_coexp[ch][k] = best_e[k];
        b->cpl_comant[ch][k] = best_c[k];
    }
}

static void
coupling_analyze_block(A52ThreadContext *tctx, int blk)
{
    A52Frame *f = &tctx->frame;
    A52Block *b = &f->blocks[blk];
    int k, i;
    double tgt_l[A52_CPL_MAX_BND];
    double tgt_r[A52_CPL_MAX_BND];
    int phase[A52_CPL_MAX_BND];
    int exp_bits;

    memset(b->cpl_coef, 0, sizeof(b->cpl_coef));
    memset(b->cpl_exp, 0, sizeof(b->cpl_exp));
    memset(b->cpl_bap, 0, sizeof(b->cpl_bap));
    memset(b->cpl_qmant, 0, sizeof(b->cpl_qmant));
    memset(b->cpl_mask, 0, sizeof(b->cpl_mask));
    memset(b->cpl_psd, 0, sizeof(b->cpl_psd));
    memset(b->cpl_grp, 0, sizeof(b->cpl_grp));
    memset(b->cpl_mstr, 0, sizeof(b->cpl_mstr));
    memset(b->cpl_coexp, 0, sizeof(b->cpl_coexp));
    memset(b->cpl_comant, 0, sizeof(b->cpl_comant));
    memset(b->cpl_phs, 0, sizeof(b->cpl_phs));
    memset(b->cpl_cplcoe, 0, sizeof(b->cpl_cplcoe));

    for (k = 0; k < f->cpl_nbnd; k++) {
        int s = f->cpl_bnd_start[k];
        int e = s + f->cpl_bnd_len[k];
        double slr = 0.0;
        double cc = 0.0, cl = 0.0, cr = 0.0;
        int ph;

        for (i = s; i < e; i++) {
            double lv = (double)b->mdct_coef[0][i];
            double rv = (double)b->mdct_coef[1][i];
            slr += lv * rv;
        }
        /* Phase-align the right spectrum to the left within the band so
         * the shared mid spectrum cannot suffer left/right cancellation. */
        ph = (slr >= 0.0) ? 1 : -1;
        phase[k] = ph;

        for (i = s; i < e; i++) {
            double lv = (double)b->mdct_coef[0][i];
            double rp = ph * (double)b->mdct_coef[1][i];
            double c = 0.5 * (lv + rp);
            b->cpl_coef[i] = (FLOAT)c;
            cc += c * c;
            cl += lv * c;
            cr += rp * c;
        }

        if (cc > 1e-18) {
            /* Least-squares band gains that reproduce L and phase-aligned
             * R from the single common spectrum. */
            tgt_l[k] = CLIP(cl / cc, 0.0, 8.0);
            tgt_r[k] = CLIP(cr / cc, 0.0, 8.0);
            if (!isfinite(tgt_l[k])) tgt_l[k] = 1.0;
            if (!isfinite(tgt_r[k])) tgt_r[k] = 1.0;
        } else {
            /* Deterministic finite handling for silent bands. */
            tgt_l[k] = 1.0;
            tgt_r[k] = 1.0;
        }
        /* phsflg=1 tells the decoder to negate the right coordinate. */
        b->cpl_phs[k] = (ph < 0) ? 1 : 0;
    }

    coupling_encode_coords(b, 0, tgt_l, f->cpl_nbnd);
    coupling_encode_coords(b, 1, tgt_r, f->cpl_nbnd);

    coupling_extract_exponents(b, f->cpl_start, f->cpl_end);
    exp_bits = coupling_encode_exponents(f, b, tctx->ctx->target_bitrate);
    f->cpl_exp_bits += exp_bits;
}

void
coupling_analyze_frame(A52ThreadContext *tctx)
{
    int blk;
    tctx->frame.cpl_exp_bits = 0;
    for (blk = 0; blk < A52_NUM_BLOCKS; blk++)
        coupling_analyze_block(tctx, blk);
}

void
coupling_prepare_block(A52ThreadContext *tctx, int blk)
{
    A52Frame *f = &tctx->frame;
    A52Block *b = &f->blocks[blk];
    int16_t bndpsd[50];

    a52_bit_alloc_calc_psd(b->cpl_exp, f->cpl_start, f->cpl_end,
                           b->cpl_psd, bndpsd);
    a52_bit_alloc_calc_mask(&f->bit_alloc, bndpsd, f->cpl_start, f->cpl_end,
                            a52_fast_gain_tab[CLIP(b->cpl_fgaincod, 0, 7)],
                            -1, -1, NULL, NULL, NULL, b->cpl_mask);
}

void
coupling_calc_bap_block(A52ThreadContext *tctx, int blk, int snr_offset)
{
    A52Frame *f = &tctx->frame;
    A52Block *b = &f->blocks[blk];

    a52_bit_alloc_calc_bap(b->cpl_mask, b->cpl_psd, f->cpl_start, f->cpl_end,
                           snr_offset, f->bit_alloc.floor, b->cpl_bap);
}

/* Coupling start critical-band index table used by the decoder bit
 * allocation (parse.c bndtab[] indexed by cplbegf). */
static const uint8_t cpl_strtbnd_tab[16] = {
    31, 35, 37, 39, 41, 42, 43, 44, 45, 45, 46, 46, 47, 47, 48, 48
};

/* Map a liba52 internal BAP selector back to the encoder spec BAP class
 * used by quant_mant_range()/coupling_write_mant_range().  The decoder
 * default case treats the selector as the direct mantissa bit width, so
 * selectors 5..12 correspond to encoder spec BAP 6..13 (writer emits B-1
 * bits), while selector 14 is the encoder's special 14-bit BAP 14 and a
 * possible selector 16 is the 16-bit BAP 15. */
static uint8_t
cpl_map_decoder_bap(int d)
{
    switch (d) {
        case 0:  return 0;
        case -1: return 1;   /* 3-level ternary group */
        case -2: return 2;   /* 5-level ternary group */
        case 3:  return 3;   /* 7-level direct (3 bits) */
        case -3: return 4;   /* 11-level binary group */
        case 4:  return 5;   /* 15-level direct (4 bits) */
        case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 12:
            return (uint8_t)(d + 1);
        case 13: return 13;
        case 14: return 14;   /* 14-bit asymmetric direct */
        case 15: case 16:    /* 16-bit direct */
            return 15;
        default:
            return 0;
    }
}

void
coupling_decoder_bap(A52ThreadContext *tctx, int blk, int q_raw)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *f = &tctx->frame;
    A52Block *b = &f->blocks[blk];
    a52_state_t st;
    expbap_t eb;
    int i;

    /* At raw Q=0 every transmitted SNR offset is zero; the reference
     * decoder's zero_snr_offsets() shortcut then forces all BAPs to zero
     * (including the coupling BAP).  Match that exactly. */
    if (q_raw == 0) {
        memset(b->cpl_bap, 0, sizeof(b->cpl_bap));
        return;
    }

    /* The decoder only reads these fields from the state while running the
     * coupling bit allocation; everything else stays zero. */
    memset(&st, 0, sizeof(st));
    memset(&eb, 0, sizeof(eb));
    st.fscod = (uint8_t)ctx->fscod;
    st.halfrate = (uint8_t)ctx->halfratecod;
    st.csnroffst = (uint8_t)(q_raw >> 4);
    /* 11-bit bit-allocation info word (same packing as output_audio_blocks) */
    st.bai = (uint16_t)((f->sdecaycod << 9) | (f->fdecaycod << 7) |
                        (f->sgaincod << 5) | (f->dbkneecod << 3) |
                        f->floorcod);
    /* 7-bit coupling SNR/fast-gain word we transmit for this block */
    st.cplba.bai = (uint8_t)(((q_raw & 0x0F) << 3) | (b->cpl_fgaincod & 7));
    st.cplba.deltbae = DELTA_BIT_NONE;
    st.cplfleak = 6;   /* cplleake codes 3,3 -> decoder leak 9-3 = 6 */
    st.cplsleak = 6;

    memcpy(eb.exp, b->cpl_exp, sizeof(eb.exp));
    a52_bit_allocate(&st, &st.cplba, cpl_strtbnd_tab[f->cpl_begf],
                     f->cpl_start, f->cpl_end, 6 << 8, 6 << 8, &eb);

    for (i = f->cpl_start; i < f->cpl_end; i++)
        b->cpl_bap[i] = cpl_map_decoder_bap((int)eb.bap[i]);
}

int
coupling_count_block_bits(const A52Frame *f)
{
    int bits;
    int k;

    bits = 1;   /* cplstre (new coupling strategy) */
    bits += 1;  /* cplinu */
    bits += 2;  /* chincpl: both stereo channels coupled */
    bits += 1;  /* phsflginu (stereo) */
    bits += 4;  /* cplbegf */
    bits += 4;  /* cplendf */
    bits += f->cpl_nsub - 1; /* cplbndstrc flags */
    for (k = 0; k < 2; k++) {
        bits += 1;              /* cplcoe */
        bits += 2;              /* mstrcplco */
        bits += f->cpl_nbnd * (4 + 4); /* cplcoexp + cplcomant */
    }
    bits += f->cpl_nbnd;        /* phsflg per band */
    bits += 1;                  /* cplleake exists */
    bits += 3 + 3;              /* cplfleakcod + cplsleakcod */

    return bits;
}

int
coupling_count_fixed_bits(const A52Frame *frame)
{
    return coupling_count_block_bits(frame);
}

int
coupling_count_exp_bits(const A52Frame *frame)
{
    return frame->cpl_exp_bits;
}

void
coupling_write_strategy(A52ThreadContext *tctx, BitWriter *bw, int blk)
{
    A52Frame *f = &tctx->frame;
    A52Block *b = &f->blocks[blk];
    int ch, k;

    /* New coupling strategy for every long block so per-block coordinate,
     * phase and energy changes take effect immediately without reuse. */
    bitwriter_writebits(bw, 1, 1);          /* cplstre */
    bitwriter_writebits(bw, 1, 1);          /* cplinu */
    for (ch = 0; ch < 2; ch++)
        bitwriter_writebits(bw, 1, 1);      /* chincpl: L and R */
    bitwriter_writebits(bw, 1, 1);          /* phsflginu (stereo) */
    bitwriter_writebits(bw, 4, f->cpl_begf);
    bitwriter_writebits(bw, 4, f->cpl_endf);

    /* cplbndstrc flags in transmission order (ncplsubnd-1 bits). */
    {
        uint32_t strc = f->cpl_bndstrc;
        for (k = 0; k < f->cpl_nsub - 1; k++) {
            bitwriter_writebits(bw, 1, strc & 1u);
            strc >>= 1;
        }
    }

    /* Coupling coordinates, channel by channel. */
    for (ch = 0; ch < 2; ch++) {
        bitwriter_writebits(bw, 1, b->cpl_cplcoe[ch]); /* cplcoe */
        bitwriter_writebits(bw, 2, b->cpl_mstr[ch]);    /* mstrcplco code */
        for (k = 0; k < f->cpl_nbnd; k++) {
            bitwriter_writebits(bw, 4, b->cpl_coexp[ch][k]);
            bitwriter_writebits(bw, 4, b->cpl_comant[ch][k]);
        }
    }

    /* Per-band right-channel phase inversion flags. */
    for (k = 0; k < f->cpl_nbnd; k++)
        bitwriter_writebits(bw, 1, b->cpl_phs[k]);
}

void
coupling_write_cplleake(A52ThreadContext *tctx, BitWriter *bw, int blk)
{
    (void)tctx;
    (void)blk;
    /* Explicit leak codes so the decoder coupling bit allocation uses
     * deterministic leak initial values. Decoder value = 9 - code;
     * code 3 -> leak 6, matching the encoder cplfleak/cplsleak setup. */
    bitwriter_writebits(bw, 1, 1);  /* cplleake */
    bitwriter_writebits(bw, 3, 3);   /* cplfleakcod */
    bitwriter_writebits(bw, 3, 3);   /* cplsleakcod */
}

void
coupling_write_expstr(A52ThreadContext *tctx, BitWriter *bw, int blk)
{
    A52Block *b = &tctx->frame.blocks[blk];
    bitwriter_writebits(bw, 2, b->cpl_strategy); /* cplexpstr */
}

void
coupling_write_exponents(A52ThreadContext *tctx, BitWriter *bw, int blk)
{
    A52Block *b = &tctx->frame.blocks[blk];
    int g;
    bitwriter_writebits(bw, 4, b->cpl_absexp); /* cplabsexp nibble */
    for (g = 0; g < b->cpl_ngrp; g++)
        bitwriter_writebits(bw, 7, b->cpl_grp[g]);
}

void
coupling_write_snr_word(A52ThreadContext *tctx, BitWriter *bw, int blk)
{
    A52Frame *f = &tctx->frame;
    A52Block *b = &f->blocks[blk];
    /* cplba.bai: fsnroffst in the high 4 bits, fgaincod in the low 3. */
    bitwriter_writebits(bw, 7, (f->fsnroffst << 3) | (b->cpl_fgaincod & 7));
}

void
coupling_count_segment(const uint8_t *bap, int start, int end,
                       int mant_cnt[5], int *bits)
{
    int i, b;
    for (i = start; i < end; i++) {
        b = bap[i];
        if (b <= 4) {
            ++mant_cnt[b];
        } else if (b <= 13) {
            *bits += b - 1;
        } else {
            *bits += 14 + ((b - 14) << 1);
        }
    }
}

void
coupling_write_mant_range(BitWriter *bw, const uint16_t *qmant,
                          const uint8_t *bap, int start, int end)
{
    int i;
    for (i = start; i < end; i++) {
        int b = bap[i];
        uint16_t q = qmant[i];
        switch (b) {
            case 0:  break;
            case 1:  if (q != 128) bitwriter_writebits(bw, 5, q);
                     break;
            case 2:  if (q != 128) bitwriter_writebits(bw, 7, q);
                     break;
            case 3:  bitwriter_writebits(bw, 3, q);
                     break;
            case 4:  if (q != 128) bitwriter_writebits(bw, 7, q);
                     break;
            case 14: bitwriter_writebits(bw, 14, q);
                     break;
            case 15: bitwriter_writebits(bw, 16, q);
                     break;
            default: bitwriter_writebits(bw, b - 1, q);
                     break;
        }
    }
}
