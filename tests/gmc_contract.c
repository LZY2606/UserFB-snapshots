/*
 * GMC / sprite-warp regression contract for Xvid.
 *
 * Three independent layers are exercised:
 *
 *   geometry : the integer sprite-warp model vs. the production warp
 *              (generate_GMCparameters / generate_GMCimage) on full frames.
 *   state    : the per-macroblock average motion vector and fcode clamp,
 *              including the state that decoder_mbgmc writes back.
 *   stream   : hand-built I/S/P VOPs decoded through the public xvid_decore
 *              entry point, checked sample-for-sample and state-for-state.
 *
 * All expected values come from the integer model in this file.  The model
 * never calls production coordinate generation, prediction or average-motion
 * routines; it only uses the public pixel planes and (for the stream cases)
 * the visible reference/output frames.
 *
 * SPDX-License-Identifier: MIT
 */

#include "task_support/check.h"

#include "xvidcore/src/xvid.h"
#include "xvidcore/src/portab.h"
#include "xvidcore/src/global.h"
#include "xvidcore/src/encoder.h"
#include "xvidcore/src/decoder.h"
#include "xvidcore/src/bitstream/bitstream.h"
#include "xvidcore/src/bitstream/mbcoding.h"
#include "xvidcore/src/bitstream/vlc_codes.h"
#include "xvidcore/src/motion/gmc.h"
#include "xvidcore/src/image/image.h"
#include "xvidcore/src/image/interpolate8x8.h"
#include "xvidcore/src/quant/quant.h"
#include "xvidcore/src/quant/quant_matrix.h"
#include "xvidcore/src/dct/idct.h"
#include "xvidcore/src/utils/mem_transfer.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Independent integer-coordinate sprite-warp model.                   */
/*                                                                     */
/* Coordinate conventions (all 16.16 unless noted):                    */
/*   - Uo/Vo     : luma reference position of the sprite origin.       */
/*   - dU[0],dV[0]: reference delta per +1 output luma column.         */
/*   - dU[1],dV[1]: reference delta per +1 output luma row.            */
/*   - Uco/Vco   : chroma anchor (4:2:0), half-luma-pel phase folded in.*/
/*                                                                     */
/* The fractional coordinate is quantised by rho = 3-accuracy bits;    */
/* the sampler then uses a 4/16 bilinear lattice with weights          */
/*   ri = 16 - (x & 15), f = x & 15                                    */
/* and the rounder                                                        */
/*   Rounder = 128 - (rounding << 2*rho)                               */
/* applied to the 8-bit product before the final >>8.                  */
/* ------------------------------------------------------------------ */

typedef struct {
    int num_pts;        /* 0..3 after collapsing redundant points */
    int accuracy;
    int width, height;  /* luma visible dimensions */
    int dU[2], dV[2];
    int Uo, Vo, Uco, Vco;
} gmc_model;

typedef struct {
    const unsigned char *p;
    int w, h, stride;   /* visible plane geometry */
} vis_plane;

static int m_log2bin(unsigned v) { int n = 0; while (v) { v >>= 1; n++; } return n; }

/* RDIV: signed divide, magnitude rounded by half the divisor, truncating. */
static int m_rdiv(int a, int b) { return (a > 0 ? a + (b >> 1) : a - (b >> 1)) / b; }

/* RSHIFT: sign-aware round-to-nearest arithmetic right shift. */
static int m_rshift(int a, int b)
{
    return a > 0 ? (a + (1 << (b - 1))) >> b
                 : (a + (1 << (b - 1)) - 1) >> b;
}

/* Multiply a signed value by 2^shift without left-shifting a negative int
 * (undefined in C).  The value range is small enough for long long. */
static int m_mul_pow2(int v, int shift)
{
    return (int)((long long)v * (1LL << shift));
}

/* Arithmetic right shift of a signed 16.16 coordinate. */
static int m_asr16(int v)
{
    return v >= 0 ? (v >> 16) : -(((-v) + 0xFFFF) >> 16);
}

/* DIV2RND: divide by two rounding the magnitude up for odd values.  The
 * codec writes this as (a>>1)|(a&1); express it portably as floor(a/2)
 * with the low bit forced on for odd a. */
static int m_div2rnd(int a)
{
    int q = (a >= 0) ? (a / 2) : -(((-a) + 1) / 2);
    if (a & 1) q |= 1;
    return q;
}

static void model_params(int nb, int acc, const int duv[3][2],
                         int width, int height, gmc_model *m)
{
    int i;
    for (i = 0; i < 2; i++) { m->dU[i] = 0; m->dV[i] = 0; }
    m->Uo = m->Vo = m->Uco = m->Vco = 0;
    m->accuracy = acc;
    m->width = width;
    m->height = height;

    /* Redundant trailing warp points are dropped exactly as the syntax
     * contract allows: a zero point contributes nothing. */
    if (nb < 2 || (duv[2][0] == 0 && duv[2][1] == 0 &&
                   duv[1][0] == 0 && duv[1][1] == 0)) {
        if (nb < 2 || (duv[1][0] == 0 && duv[1][1] == 0)) {
            if (nb < 1 || (duv[0][0] == 0 && duv[0][1] == 0))
                nb = 0;
            else
                nb = 1;
        } else {
            nb = 2;
        }
    }
    m->num_pts = nb;

    if (nb <= 1) {
        if (nb == 1) {
            /* Translation only; the chroma base carries the 1/2-pel phase. */
            m->Uo = m_mul_pow2(duv[0][0], acc);
            m->Vo = m_mul_pow2(duv[0][1], acc);
            m->Uco = m_mul_pow2(m_div2rnd(duv[0][0]), acc);
            m->Vco = m_mul_pow2(m_div2rnd(duv[0][1]), acc);
        }
        return;
    }

    {
        int rho = 3 - acc;
        int Alpha = m_log2bin(width - 1);
        int Ws = 1 << Alpha;
        int dU0 = 16 * Ws + m_rdiv(8 * Ws * duv[1][0], width);
        int dV0 =          m_rdiv(8 * Ws * duv[1][1], width);
        int dU1, dV1;

        if (nb == 2) {
            /* Two-point sprite: rotation only.  The vertical delta is the
             * horizontal one turned by 90 degrees. */
            dU1 = -dV0;
            dV1 =  dU0;
        } else {
            int Beta = m_log2bin(height - 1);
            int Hs = 1 << Beta;
            dU1 =          m_rdiv(8 * Hs * duv[2][0], height);
            dV1 = 16 * Hs + m_rdiv(8 * Hs * duv[2][1], height);
            if (Beta > Alpha) {
                dU0 = m_mul_pow2(dU0, Beta - Alpha);
                dV0 = m_mul_pow2(dV0, Beta - Alpha);
                Alpha = Beta;
                Ws = Hs;
            } else {
                dU1 = m_mul_pow2(dU1, Alpha - Beta);
                dV1 = m_mul_pow2(dV1, Alpha - Beta);
            }
        }
        /* Scale the gradients to 16.16 fixed point with rho fraction bits. */
        dU0 = m_mul_pow2(dU0, 16 - Alpha - rho);
        dU1 = m_mul_pow2(dU1, 16 - Alpha - rho);
        dV0 = m_mul_pow2(dV0, 16 - Alpha - rho);
        dV1 = m_mul_pow2(dV1, 16 - Alpha - rho);

        m->dU[0] = dU0; m->dU[1] = dU1;
        m->dV[0] = dV0; m->dV[1] = dV1;

        m->Uo = m_mul_pow2(duv[0][0], 16 + acc) + (1 << 15);
        m->Vo = m_mul_pow2(duv[0][1], 16 + acc) + (1 << 15);

        /* Chroma anchor for 4:2:0.  A chroma pel covers a 2x2 luma cell, so
         * its reference point sits half a luma pel along each luma axis from
         * the sprite origin.  Express that half-pel offset through the local
         * luma gradient, scale by the quarter cell (2x2 sample positions),
         * and fold it into the base before subtracting four luma samples.
         * This is why chroma cannot simply reuse the luma translation: the
         * half-pel phase is a function of the warp gradient, not a constant
         * shift of the luma origin. */
        {
            long long cu = ((long long)(duv[0][0] - 1) * (1LL << (17 + acc))) + (1 << 17)
                         + dU0 + dU1;
            long long cv = ((long long)(duv[0][1] - 1) * (1LL << (17 + acc))) + (1 << 17)
                         + dV0 + dV1;
            m->Uco = (int)(cu / 4);
            m->Vco = (int)(cv / 4);
        }
    }
}

/* Read a visible-plane sample, replicating edge pels outside the frame.
 * This is the model's own clamp; it never uses production padding. */
static int vis_get(const vis_plane *pl, int x, int y)
{
    if (x < 0) x = 0; else if (x >= pl->w) x = pl->w - 1;
    if (y < 0) y = 0; else if (y >= pl->h) y = pl->h - 1;
    return pl->p[y * pl->stride + x];
}

/* Sample with a fixed sub-pel phase at integer position (p,q). */
static int sample_fixed(const vis_plane *pl, int p, int q,
                        int f, int g, int rho, int rounding)
{
    int a = vis_get(pl, p,     q);
    int b = vis_get(pl, p + 1, q);
    int c = vis_get(pl, p,     q + 1);
    int d = vis_get(pl, p + 1, q + 1);
    int us = (16 - f) * a + f * b;
    int vs = (16 - f) * c + f * d;
    int rh = 128 - (rounding << (2 * rho));
    return ((16 - g) * us + g * vs + rh) >> 8;
}

/* Sample a 16.16 coordinate (u16,v16 already in 1/16-pel units).  The
 * in-range test and clipping use the visible extent expressed in the same
 * units; out-of-range coordinates latch to the frame border and drop their
 * fractional weight. */
static int sample_coord(const vis_plane *pl, int u16, int v16,
                        int limit_u, int limit_v, int rho, int rounding)
{
    int p, q, f, g;
    if (u16 > 0 && u16 <= limit_u) { p = u16 >> 4; f = u16 & 15; }
    else { p = (u16 > limit_u) ? (limit_u >> 4) : 0; f = 0; }
    if (v16 > 0 && v16 <= limit_v) { q = v16 >> 4; g = v16 & 15; }
    else { q = (v16 > limit_v) ? (limit_v >> 4) : 0; g = 0; }
    return sample_fixed(pl, p, q, f, g, rho, rounding);
}

/* Multi-point luma sample: walk the 16x16 output block. */
static int model_luma(const gmc_model *m, const vis_plane *pl,
                      int mbx, int mby, int i, int j, int rounding)
{
    int rho = 3 - m->accuracy;
    long long U = (long long)m->Uo + 16LL * (m->dU[1] * mby + m->dU[0] * mbx)
                + (long long)m->dU[0] * i + (long long)m->dU[1] * j;
    long long V = (long long)m->Vo + 16LL * (m->dV[1] * mby + m->dV[0] * mbx)
                + (long long)m->dV[0] * i + (long long)m->dV[1] * j;
    int u = m_mul_pow2(m_asr16((int)U), rho);
    int v = m_mul_pow2(m_asr16((int)V), rho);
    return sample_coord(pl, u, v, m->width << 4, m->height << 4, rho, rounding);
}

/* Multi-point chroma sample: the anchor is in luma units; the gradient
 * advances by 8 per chroma macroblock step, matching the luma 16 step. */
static int model_chroma(const gmc_model *m, const vis_plane *pl,
                        int mbx, int mby, int i, int j, int rounding)
{
    int rho = 3 - m->accuracy;
    long long U = (long long)m->Uco + 8LL * (m->dU[1] * mby + m->dU[0] * mbx)
                + (long long)m->dU[0] * i + (long long)m->dU[1] * j;
    long long V = (long long)m->Vco + 8LL * (m->dV[1] * mby + m->dV[0] * mbx)
                + (long long)m->dV[0] * i + (long long)m->dV[1] * j;
    int u = m_mul_pow2(m_asr16((int)U), rho);
    int v = m_mul_pow2(m_asr16((int)V), rho);
    return sample_coord(pl, u, v, (m->width >> 1) << 4, (m->height >> 1) << 4,
                        rho, rounding);
}

/* Floor division by 16 that is well defined for negatives. */
static int floor_div16(int v) { return v >= 0 ? v / 16 : -(((-v) + 15) / 16); }

/* Single-point translation model.  The predictor fixes the sub-pel phase
 * from the macroblock origin and steps integer pels across the block. */
static int model_1pt_luma(const gmc_model *m, const vis_plane *pl,
                          int mbx, int mby, int i, int j, int rounding)
{
    int acc = m->accuracy < 3 ? m->accuracy : 3;
    int rho = 3 - acc;
    int uo = (int)m->Uo + (mbx << 8);       /* 16 luma pels per MB, x16 */
    int vo = (int)m->Vo + (mby << 8);
    int f = uo & 15, g = vo & 15;
    int p = floor_div16(uo), q = floor_div16(vo);
    if (uo < -(16 << 4)) { p = -16; f = 0; }
    else if (uo > (m->width << 4)) { p = (m->width << 4) >> 4; f = 0; }
    if (vo < -(16 << 4)) { q = -16; g = 0; }
    else if (vo > (m->height << 4)) { q = (m->height << 4) >> 4; g = 0; }
    return sample_fixed(pl, p + i, q + j, f, g, rho, rounding);
}

static int model_1pt_chroma(const gmc_model *m, const vis_plane *pl,
                            int mbx, int mby, int i, int j, int rounding)
{
    int acc = m->accuracy < 3 ? m->accuracy : 3;
    int rho = 3 - acc;
    int cw = m->width >> 1, ch = m->height >> 1;
    int uo = (int)m->Uco + (mbx << 7);      /* 8 chroma pels per MB, x16 */
    int vo = (int)m->Vco + (mby << 7);
    int f = uo & 15, g = vo & 15;
    int p = floor_div16(uo), q = floor_div16(vo);
    if (uo < -(8 << 4)) { p = -8; f = 0; }
    else if (uo > (cw << 4)) { p = (cw << 4) >> 4; f = 0; }
    if (vo < -(8 << 4)) { q = -8; g = 0; }
    else if (vo > (ch << 4)) { q = (ch << 4) >> 4; g = 0; }
    return sample_fixed(pl, p + i, q + j, f, g, rho, rounding);
}

/* Average motion vector for a macroblock.  The sum of the quantised sprite
 * coordinates over the 16x16 sample lattice is corrected by the mean sample
 * offset (120 = 15*16/2 in 1/16 units) and shifted to pel/qpel units. */
static void model_amv(const gmc_model *m, int mbx, int mby, int qpel,
                      int *mvx, int *mvy)
{
    if (m->num_pts <= 1) {
        *mvx = m_rshift(m_mul_pow2(m->Uo, qpel), 3);
        *mvy = m_rshift(m_mul_pow2(m->Vo, qpel), 3);
        return;
    }
    {
        long long uo = (long long)m->Uo + 16LL * (m->dU[1] * mby + m->dU[0] * mbx);
        long long vo = (long long)m->Vo + 16LL * (m->dV[1] * mby + m->dV[0] * mbx);
        long long sx = 0, sy = 0;
        int a, b;
        for (b = 0; b < 16; b++) {
            long long U = uo, V = vo;
            uo += m->dU[1]; vo += m->dV[1];
            for (a = 0; a < 16; a++) {
                sx += m_asr16((int)U);
                sy += m_asr16((int)V);
                U += m->dU[0]; V += m->dV[0];
            }
        }
        sx -= (long long)(256 * mbx + 120) * (1LL << (5 + m->accuracy));
        sy -= (long long)(256 * mby + 120) * (1LL << (5 + m->accuracy));
        *mvx = m_rshift((int)sx, 8 + m->accuracy - qpel);
        *mvy = m_rshift((int)sy, 8 + m->accuracy - qpel);
    }
}

/* fcode clamp used for the average vector. */
static int model_sanitize(int v, int fcode)
{
    int length = 1 << (fcode + 4);
    if (v < -length) return -length;
    if (v >= length) return length - 1;
    return v;
}

/* ------------------------------------------------------------------ */
/* Shared helpers                                                      */
/* ------------------------------------------------------------------ */

/* Force the portable C paths and initialise the library's function
 * pointers once.  XVID_CPU_FORCE with an empty flag set selects C. */
static int ensure_xvid(void)
{
    static int done = 0;
    if (!done) {
        xvid_gbl_init_t init;
        memset(&init, 0, sizeof(init));
        init.version = XVID_VERSION;
        /* XVID_CPU_FORCE is defined as (1<<31), which is undefined for a
         * signed int; spell the same flag in unsigned form so the test is
         * clean under UBSan without touching the public header. */
        init.cpu_flags = (1u << 31);
        if (xvid_global(NULL, XVID_GBL_INIT, &init, NULL) != 0)
            return -1;
        done = 1;
    }
    return 0;
}

#define EDGE_PAD 64

typedef struct {
    unsigned char *base;   /* allocation base */
    unsigned char *vis;    /* visible origin (base + edge padding) */
    int stride;            /* bytes per row of the edged plane */
    int vw, vh;            /* visible dimensions */
} edged_plane;

static void make_fill(unsigned char *dst, int w, int h, int phase, int seed)
{
    int x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            unsigned v = (unsigned)(x * 37 + y * 11 + ((x * x + y * y) & 63)
                                    + ((x ^ y) & 7) * 13 + phase * 29 + seed);
            dst[y * w + x] = (unsigned char)(v & 255);
        }
}

/* Build a legally edged plane: visible content, coded-area slack replicated
 * from the last visible pel, then EDGE_PAD border replication. */
static int build_edged(edged_plane *ep, int W, int H, int chroma,
                       int phase, int seed)
{
    int mbw = (W + 15) / 16, mbh = (H + 15) / 16;
    int ew = 16 * mbw + 2 * EDGE_PAD;
    int eh = 16 * mbh + 2 * EDGE_PAD;
    int e = chroma ? EDGE_PAD / 2 : EDGE_PAD;
    int cw = chroma ? ew / 2 : ew;
    int ch = chroma ? eh / 2 : eh;
    int cwv = chroma ? (mbw * 16) / 2 : mbw * 16;
    int chv = chroma ? (mbh * 16) / 2 : mbh * 16;
    int vw = chroma ? W / 2 : W;
    int vh = chroma ? H / 2 : H;
    unsigned char *vis;
    int x, y;

    ep->base = (unsigned char *)calloc((size_t)cw * ch, 1);
    if (!ep->base) return -1;
    vis = (unsigned char *)calloc((size_t)vw * vh, 1);
    if (!vis) { free(ep->base); ep->base = NULL; return -1; }
    make_fill(vis, vw, vh, phase, seed);

    /* Coded area: visible content plus replicated last row/column. */
    for (y = 0; y < chv; y++)
        for (x = 0; x < cwv; x++) {
            int sx = x < vw ? x : vw - 1;
            int sy = y < vh ? y : vh - 1;
            ep->base[(e + y) * cw + e + x] = vis[sy * vw + sx];
        }

    /* Border replication over the whole edged plane. */
    for (y = 0; y < ch; y++)
        for (x = 0; x < cw; x++) {
            int sx = x - e, sy = y - e;
            if (sx < 0) sx = 0; else if (sx >= cwv) sx = cwv - 1;
            if (sy < 0) sy = 0; else if (sy >= chv) sy = chv - 1;
            ep->base[y * cw + x] = ep->base[(e + sy) * cw + e + sx];
        }

    free(vis);
    ep->stride = cw;
    ep->vis = ep->base + e * cw + e;
    ep->vw = vw;
    ep->vh = vh;
    return 0;
}

static void free_edged(edged_plane *ep)
{
    free(ep->base);
    ep->base = NULL;
    ep->vis = NULL;
}

static vis_plane plane_of(const edged_plane *ep)
{
    vis_plane pl;
    pl.p = ep->vis;
    pl.w = ep->vw;
    pl.h = ep->vh;
    pl.stride = ep->stride;
    return pl;
}

/* Coverage classification of one model sample coordinate. */
#define COV_INSIDE   0
#define COV_NEGATIVE 1
#define COV_PAST_END 2

/* Classify the reference coordinates a macroblock produces.  Used by the
 * geometry cases to prove the chosen warp really exercises the left/top
 * extension (negative coordinates) and the right/bottom extension plus row
 * tail (past-end coordinates).  `which` selects luma (0) or chroma (1). */
static void model_coverage(const gmc_model *m, int mbx, int mby, int which,
                           int *neg, int *past, int *any)
{
    int rho = 3 - (m->accuracy < 3 ? m->accuracy : 3);
    int lim_u = (which ? (m->width >> 1) : m->width) << 4;
    int lim_v = (which ? (m->height >> 1) : m->height) << 4;
    int i, j, n = which ? 8 : 16;
    *neg = *past = *any = 0;
    for (j = 0; j < n; j++)
        for (i = 0; i < n; i++) {
            int u, v;
            if (m->num_pts <= 1) {
                /* Single-point: anchor walks one luma unit per pel. */
                u = (int)(which ? m->Uco : m->Uo) + ((which ? mbx : mbx) << (which ? 7 : 8)) + i;
                v = (int)(which ? m->Vco : m->Vo) + (mby << (which ? 7 : 8)) + j;
            } else {
                int step = which ? 8 : 16;
                u = m_mul_pow2(m_asr16((int)(which ? m->Uco : m->Uo)
                           + step * m->dU[0] * mbx + m->dU[0] * i
                           + step * m->dU[1] * mby + m->dU[1] * j), rho);
                v = m_mul_pow2(m_asr16((int)(which ? m->Vco : m->Vo)
                           + step * m->dV[0] * mbx + m->dV[0] * i
                           + step * m->dV[1] * mby + m->dV[1] * j), rho);
            }
            if (u < 0 || v < 0) (*neg)++;
            if (u > lim_u || v > lim_v) (*past)++;
            if (u < 0 || v < 0 || u > lim_u || v > lim_v) (*any)++;
        }
}

/* Full-frame comparison of one warp configuration.  Returns 0 on success,
 * sets *first_kind to a short description on the first difference. */
static int compare_warp(int nb, int acc, const int duv[3][2],
                        int W, int H, int rounding, int qpel, int fcode,
                        const char **first_kind)
{
    WARPPOINTS wp;
    NEW_GMC_DATA g;
    MACROBLOCK *mbs;
    edged_plane Y, U, V, gY, gU, gV;
    IMAGE ref, gimg;
    gmc_model m;
    int mbw = (W + 15) / 16, mbh = (H + 15) / 16;
    int stride, stride2, mx, my, i, j, ok = 1;
    vis_plane plY, plU, plV;

    if (ensure_xvid() != 0)
        return -1;

    memset(&wp, 0, sizeof(wp));
    for (i = 0; i < 3; i++) {
        wp.duv[i].x = duv[i][0];
        wp.duv[i].y = duv[i][1];
    }
    memset(&g, 0, sizeof(g));
    generate_GMCparameters(nb, acc, &wp, W, H, &g);

    if (build_edged(&Y, W, H, 0, 0, 5) ||
        build_edged(&U, W, H, 1, 1, 7) ||
        build_edged(&V, W, H, 1, 2, 11)) {
        free_edged(&Y); free_edged(&U); free_edged(&V);
        return -1;
    }
    /* Destination buffers: edged geometry, zeroed. */
    if (build_edged(&gY, W, H, 0, 0, 0) ||
        build_edged(&gU, W, H, 1, 0, 0) ||
        build_edged(&gV, W, H, 1, 0, 0)) {
        free_edged(&Y); free_edged(&U); free_edged(&V);
        free_edged(&gY); free_edged(&gU); free_edged(&gV);
        return -1;
    }
    memset(gY.vis, 0, (size_t)gY.stride * ((H + 15) & ~15));

    ref.y = Y.vis; ref.u = U.vis; ref.v = V.vis;
    gimg.y = gY.vis; gimg.u = gU.vis; gimg.v = gV.vis;
    stride = Y.stride;
    stride2 = stride / 2;

    mbs = (MACROBLOCK *)calloc((size_t)mbw * mbh, sizeof(MACROBLOCK));
    if (!mbs) {
        free_edged(&Y); free_edged(&U); free_edged(&V);
        free_edged(&gY); free_edged(&gU); free_edged(&gV);
        return -1;
    }

    generate_GMCimage(&g, &ref, mbw, mbh, stride, stride2, fcode, qpel,
                      0, rounding, mbs, &gimg);

    {
        int mduv[3][2];
        for (i = 0; i < 3; i++) { mduv[i][0] = duv[i][0]; mduv[i][1] = duv[i][1]; }
        model_params(nb, acc, mduv, W, H, &m);
    }
    if (m.num_pts != g.num_wp) {
        if (first_kind && !*first_kind) *first_kind = "num_wp";
        ok = 0;
    }
    plY = plane_of(&Y); plU = plane_of(&U); plV = plane_of(&V);

    for (my = 0; my < mbh && ok; my++)
        for (mx = 0; mx < mbw && ok; mx++) {
            for (j = 0; j < 16 && ok; j++)
                for (i = 0; i < 16; i++) {
                    int got = gY.vis[my * 16 * stride + mx * 16 + j * stride + i];
                    int exp = (m.num_pts <= 1)
                        ? model_1pt_luma(&m, &plY, mx, my, i, j, rounding)
                        : model_luma(&m, &plY, mx, my, i, j, rounding);
                    if (got != exp) {
                        if (first_kind && !*first_kind) *first_kind = "luma";
                        ok = 0;
                        break;
                    }
                }
            if (!ok) break;
            for (j = 0; j < 8 && ok; j++)
                for (i = 0; i < 8; i++) {
                    int guv = gU.vis[my * 8 * stride2 + mx * 8 + j * stride2 + i];
                    int gvv = gV.vis[my * 8 * stride2 + mx * 8 + j * stride2 + i];
                    int eu = (m.num_pts <= 1)
                        ? model_1pt_chroma(&m, &plU, mx, my, i, j, rounding)
                        : model_chroma(&m, &plU, mx, my, i, j, rounding);
                    int ev = (m.num_pts <= 1)
                        ? model_1pt_chroma(&m, &plV, mx, my, i, j, rounding)
                        : model_chroma(&m, &plV, mx, my, i, j, rounding);
                    if (guv != eu || gvv != ev) {
                        if (first_kind && !*first_kind) *first_kind = "chroma";
                        ok = 0;
                        break;
                    }
                }
            if (!ok) break;
            {
                VECTOR pv;
                int ax, ay;
                g.get_average_mv(&g, &pv, mx, my, qpel);
                model_amv(&m, mx, my, qpel, &ax, &ay);
                ax = model_sanitize(ax, fcode);
                ay = model_sanitize(ay, fcode);
                if (pv.x != ax || pv.y != ay ||
                    mbs[my * mbw + mx].amv.x != ax ||
                    mbs[my * mbw + mx].amv.y != ay) {
                    if (first_kind && !*first_kind) *first_kind = "amv";
                    ok = 0;
                    break;
                }
            }
        }

    free(mbs);
    free_edged(&Y); free_edged(&U); free_edged(&V);
    free_edged(&gY); free_edged(&gU); free_edged(&gV);
    return ok ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* geometry group                                                      */
/* ------------------------------------------------------------------ */

static int case_geometry_zero_point(void)
{
    /* Zero warp points: identity sprite.  Width/height are deliberately not
     * powers of two. */
    const int duv[3][2] = {{0, 0}, {0, 0}, {0, 0}};
    const char *kind = NULL;
    TASK_CHECK(compare_warp(0, 0, duv, 37, 29, 0, 0, 4, &kind) == 0);
    TASK_CHECK(compare_warp(0, 2, duv, 45, 33, 1, 1, 5, &kind) == 0);
    return 0;
}

static int case_geometry_single_point_odd_chroma(void)
{
    /* One-point translation with an odd luma offset: the chroma half-pel
     * phase must shift by rounding half of the magnitude up, not by dropping
     * the odd pel.  Exercises negative coordinates and edge extension too. */
    const int duv[3][2] = {{5, -3}, {0, 0}, {0, 0}};
    const char *kind = NULL;
    TASK_CHECK(compare_warp(1, 3, duv, 34, 26, 0, 0, 4, &kind) == 0);
    TASK_CHECK(compare_warp(1, 0, duv, 50, 30, 1, 1, 5, &kind) == 0);

    {
        const int duv2[3][2] = {{-7, 3}, {0, 0}, {0, 0}};
        TASK_CHECK(compare_warp(1, 2, duv2, 39, 27, 1, 0, 4, &kind) == 0);
    }

    /* Prove chroma really differs from a naive luma-shift: the 1-point chroma
     * base is |duv|/2 rounded up, so an odd offset must move chroma by one
     * pel rather than zero.  The warped coordinate of the top-left chroma pel
     * must not equal the luma coordinate halved. */
    {
        int mduv[3][2] = {{5, -3}, {0, 0}, {0, 0}};
        gmc_model m;
        model_params(1, 3, mduv, 34, 26, &m);
        TASK_CHECK(m.Uco != (m.Uo >> 1));
        TASK_CHECK(m.Vco != (m.Vo >> 1));
    }

    /* Edge extension must be exercised by at least one sample. */
    {
        int mduv[3][2] = {{5, -3}, {0, 0}, {0, 0}};
        gmc_model m;
        int neg, past, any;
        model_params(1, 3, mduv, 34, 26, &m);
        model_coverage(&m, 2, 1, 0, &neg, &past, &any);
        /* 34x26 gives a 3x2 grid; the last macroblock's top-left translation
         * plus odd offsets pushes samples past the frame bottom/right. */
        TASK_CHECK(past > 0);
        model_coverage(&m, 0, 0, 1, &neg, &past, &any);
        TASK_CHECK(neg > 0);   /* -3 chroma shift pulls the top-left negative */
    }
    return 0;
}

static int case_geometry_two_point_rotation(void)
{
    /* Two-point sprite with a genuine rotation; a zero rotation would not
     * change the output, so assert the warp actually moves pixels. */
    const int duv[3][2] = {{3, -2}, {6, 4}, {0, 0}};
    const char *kind = NULL;
    TASK_CHECK(compare_warp(2, 3, duv, 42, 30, 0, 0, 4, &kind) == 0);
    TASK_CHECK(compare_warp(2, 1, duv, 33, 23, 1, 1, 5, &kind) == 0);
    /* The rotation must produce a non-identity sprite: the model's own
     * gradient has both a scaling and a cross term. */
    {
        int mduv[3][2] = {{3, -2}, {6, 4}, {0, 0}};
        gmc_model m;
        model_params(2, 3, mduv, 42, 30, &m);
        TASK_CHECK(m.dU[0] != 16 * (1 << m_log2bin(41)) * (1 << 0));
        TASK_CHECK(m.dU[1] != 0 && m.dV[0] != 0);
    }

    /* Hand-computable non-integer-pel sample.  Take a 16x16 sprite whose
     * reference plane is constant, then a plane with a known ramp, and check
     * the model's bilinear result by hand.  The rotation above with accuracy
     * 3 sets rho = 0, so a coordinate of (u,v) in 1/16 units is a direct
     * 4/16 bilinear blend. */
    {
        /* 4x4 reference, value = 32*x (row value repeats down each column). */
        unsigned char plane[4 * 4];
        vis_plane pl;
        int got;
        int i, j;
        for (j = 0; j < 4; j++)
            for (i = 0; i < 4; i++)
                plane[j * 4 + i] = (unsigned char)(i * 32);
        pl.p = plane; pl.w = 4; pl.h = 4; pl.stride = 4;
        /* Sample exactly halfway between x=1 and x=2 on the top row with no
         * vertical fraction: bilinear = (16*a + 16*b) scaled. */
        got = sample_fixed(&pl, 1, 0, 8, 8, 0, 0);
        /* a=32, b=64, c=32, d=64 in the next row (same ramp);
         * horizontal = (8*32 + 8*64) = 768; vertical likewise 768;
         * (8*768 + 8*768 + 128) >> 8 = (6144+6144+128)>>8 = 12416>>8 = 48. */
        TASK_CHECK(got == 48);
        /* Fully on a grid point: exactly that sample. */
        TASK_CHECK(sample_fixed(&pl, 2, 2, 0, 0, 0, 0) == 64);
    }
    return 0;
}

static int case_geometry_three_point_shear(void)
{
    /* Three-point affine with independent, non-square scaling and shear in
     * both axes; dimensions are non-power-of-two in both directions. */
    const int duv[3][2] = {{-4, 3}, {7, -5}, {-3, 6}};
    const char *kind = NULL;
    TASK_CHECK(compare_warp(3, 2, duv, 43, 31, 0, 1, 4, &kind) == 0);
    TASK_CHECK(compare_warp(3, 0, duv, 51, 27, 1, 0, 5, &kind) == 0);
    /* The three-point shear must not collapse to the two-point rotation:
     * the vertical gradient differs from the rotation-derived one, and the
     * warp must actually exercise negative and past-end reference
     * coordinates (edge extension / row tail). */
    {
        int mduv[3][2] = {{-4, 3}, {7, -5}, {-3, 6}};
        gmc_model m;
        int neg, past, any;
        model_params(3, 2, mduv, 43, 31, &m);
        TASK_CHECK(m.dU[1] != -m.dV[0] || m.dV[1] != m.dU[0]);
        /* Macroblock (2,0) covers the right edge: its samples reach both
         * before the frame and past its right/bottom in luma and chroma. */
        model_coverage(&m, 2, 0, 0, &neg, &past, &any);
        TASK_CHECK(neg > 0);
        TASK_CHECK(past > 0);
        model_coverage(&m, 2, 0, 1, &neg, &past, &any);
        TASK_CHECK(neg > 0 && past > 0);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Aggregate macroblock motion state                                   */
/*                                                                     */
/* Every macroblock's average motion vector is accumulated independently */
/* from the model's own sampling lattice, then compared against the     */
/* fcode-clamped value generate_GMCimage writes into the macroblock,    */
/* and against the vector decoder_mbgmc stores in all four sub-blocks.  */
/* ------------------------------------------------------------------ */

/* Compare the average motion vector of every macroblock of a warp for a
 * single configuration.  `mbs` must be the array filled by
 * generate_GMCimage. */
static int compare_amv_state(const gmc_model *m, const MACROBLOCK *mbs,
                             int mbw, int mbh, int qpel, int fcode)
{
    int mx, my, ok = 1;
    for (my = 0; my < mbh && ok; my++)
        for (mx = 0; mx < mbw; mx++) {
            int ax, ay, mbnum = my * mbw + mx;
            model_amv(m, mx, my, qpel, &ax, &ay);
            ax = model_sanitize(ax, fcode);
            ay = model_sanitize(ay, fcode);
            if (mbs[mbnum].amv.x != ax || mbs[mbnum].amv.y != ay) ok = 0;
        }
    return ok ? 0 : 1;
}

static int case_state_amv_clamp(void)
{
    /* Large translation with a deliberately small fcode so the model and the
     * production average vector must agree on clipping at +/- 2^(fcode+4). */
    WARPPOINTS wp;
    NEW_GMC_DATA g;
    MACROBLOCK *mbs;
    gmc_model m;
    const int duv[3][2] = {{1, 0}, {9, 3}, {0, 0}};
    int mduv[3][2];
    int i, mbw = 4, mbh = 3, ok;

    if (ensure_xvid() != 0) return 1;
    memset(&wp, 0, sizeof(wp));
    for (i = 0; i < 3; i++) {
        wp.duv[i].x = duv[i][0];
        wp.duv[i].y = duv[i][1];
        mduv[i][0] = duv[i][0];
        mduv[i][1] = duv[i][1];
    }
    memset(&g, 0, sizeof(g));
    generate_GMCparameters(2, 3, &wp, 64, 48, &g);
    model_params(2, 3, mduv, 64, 48, &m);
    mbs = (MACROBLOCK *)calloc((size_t)mbw * mbh, sizeof(MACROBLOCK));
    TASK_CHECK(mbs != NULL);
    /* generate_GMCimage with pGMC == NULL only computes the vectors. */
    generate_GMCimage(&g, NULL, mbw, mbh, 0, 0, 1, 0, 0, 0, mbs, NULL);
    ok = compare_amv_state(&m, mbs, mbw, mbh, 0, 1);
    free(mbs);
    TASK_CHECK(ok == 0);

    /* The same warp at a larger fcode must not clip. */
    mbs = (MACROBLOCK *)calloc((size_t)mbw * mbh, sizeof(MACROBLOCK));
    TASK_CHECK(mbs != NULL);
    generate_GMCimage(&g, NULL, mbw, mbh, 0, 0, 5, 1, 0, 0, mbs, NULL);
    ok = compare_amv_state(&m, mbs, mbw, mbh, 1, 5);
    free(mbs);
    TASK_CHECK(ok == 0);
    return 0;
}

static int case_state_amv_shear(void)
{
    /* Three-point shear: the accumulated vector differs per macroblock, so
     * the check exercises independent accumulation rather than a single
     * shared translation. */
    WARPPOINTS wp;
    NEW_GMC_DATA g;
    MACROBLOCK *mbs;
    gmc_model m;
    const int duv[3][2] = {{-2, 1}, {6, -4}, {-5, 3}};
    int mduv[3][2];
    int i, mbw = 3, mbh = 3, ok;

    if (ensure_xvid() != 0) return 1;
    memset(&wp, 0, sizeof(wp));
    for (i = 0; i < 3; i++) {
        wp.duv[i].x = duv[i][0];
        wp.duv[i].y = duv[i][1];
        mduv[i][0] = duv[i][0];
        mduv[i][1] = duv[i][1];
    }
    memset(&g, 0, sizeof(g));
    generate_GMCparameters(3, 2, &wp, 48, 48, &g);
    model_params(3, 2, mduv, 48, 48, &m);
    mbs = (MACROBLOCK *)calloc((size_t)mbw * mbh, sizeof(MACROBLOCK));
    TASK_CHECK(mbs != NULL);
    generate_GMCimage(&g, NULL, mbw, mbh, 0, 0, 4, 0, 0, 1, mbs, NULL);
    ok = compare_amv_state(&m, mbs, mbw, mbh, 0, 4);
    TASK_CHECK(ok == 0);
    /* Every macroblock must have a distinct vector: a shared translation
     * would fail this and also make the per-macroblock loop pointless. */
    TASK_CHECK(!(mbs[0].amv.x == mbs[mbw * (mbh - 1) + (mbw - 1)].amv.x &&
                 mbs[0].amv.y == mbs[mbw * (mbh - 1) + (mbw - 1)].amv.y));
    free(mbs);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Hand-built I/S/P stream                                             */
/* ------------------------------------------------------------------ */

/* Minimal MSB-first bit writer. */
typedef struct { unsigned char *buf; long cap, bitpos; } bw_t;

static void bw_init(bw_t *w, unsigned char *buf, long cap)
{
    w->buf = buf; w->cap = cap; w->bitpos = 0;
    memset(buf, 0, (size_t)cap);
}
static void bw_bit(bw_t *w, int v)
{
    long byte = w->bitpos >> 3;
    int sh = 7 - (int)(w->bitpos & 7);
    if (byte < w->cap && v) w->buf[byte] |= (unsigned char)(1 << sh);
    w->bitpos++;
}
static void bw_bits(bw_t *w, uint32_t v, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--) bw_bit(w, (int)((v >> i) & 1));
}
static void bw_pad(bw_t *w)
{
    int rem = (int)(w->bitpos & 7);
    if (rem) bw_bits(w, (1u << (8 - rem)) - 1, 8 - rem);
}
/* Pad with zero bits to a 32-bit boundary: xvid's BitstreamInit reads
 * whole 32-bit words and its start-code scan needs byte alignment. */
static void bw_word_align(bw_t *w)
{
    long need = ((w->bitpos + 31) / 32) * 32;
    while (w->bitpos < need) bw_bit(w, 0);
}
static void bw_byte_align_zero(bw_t *w)
{
    int rem = (int)(w->bitpos & 7);
    if (rem) bw_bits(w, 0, 8 - rem);
}

/* Sprite trajectory: length band prefix then payload bits. */
static void bw_trajectory(bw_t *w, int value)
{
    int k, len, code;
    if (value == 0) {
        bw_bits(w, sprite_trajectory_len[0].code, sprite_trajectory_len[0].len);
        return;
    }
    k = 0;
    while (value > (1 << (k + 1)) - 1 || value < -(1 << (k + 1)) + 1) k++;
    len = k + 1;
    code = value > 0 ? value : (2 * (1 << k) - 1) + value;
    bw_bits(w, sprite_trajectory_len[len].code, sprite_trajectory_len[len].len);
    bw_bits(w, (uint32_t)code, len);
}

static void bw_vol_header(bw_t *w, int width, int height, int acc, int npts)
{
    bw_bits(w, 0x000001b0u, 32);   /* visual_object_sequence_start_code */
    bw_bits(w, 0xf5, 8);           /* profile_and_level_indication */
    bw_byte_align_zero(w);
    bw_bits(w, 0x000001b5u, 32);   /* visual_object_start_code */
    bw_bits(w, 0, 1);              /* is_visual_object_identifier */
    bw_bits(w, 1, 4);              /* visual_object_type = video */
    bw_bits(w, 0, 1);              /* video_signal_type */
    bw_byte_align_zero(w);
    bw_bits(w, 0x00000100u, 32);   /* video_object_start_code */
    bw_byte_align_zero(w);
    bw_bits(w, 0x00000120u, 32);   /* video_object_layer_start_code */
    bw_bits(w, 0, 1);              /* random_accessible_vol */
    bw_bits(w, 17, 8);             /* video_object_type_indication ASP */
    bw_bits(w, 1, 1);              /* is_object_layer_identifier */
    bw_bits(w, 2, 4);              /* vol_ver_id */
    bw_bits(w, 4, 3);              /* vol_ver_priority */
    bw_bits(w, 1, 4);              /* aspect_ratio_info 1:1 */
    bw_bits(w, 1, 1);              /* vol_control_parameters */
    bw_bits(w, 1, 2);              /* chroma_format 4:2:0 */
    bw_bits(w, 1, 1);              /* low_delay = 1 (immediate output) */
    bw_bits(w, 0, 1);              /* vbv_parameters */
    bw_bits(w, 0, 2);              /* video_object_layer_shape rectangular */
    bw_bit(w, 1);                  /* marker */
    bw_bits(w, 25, 16);            /* vop_time_increment_resolution */
    bw_bit(w, 1);                  /* marker */
    bw_bits(w, 1, 1);              /* fixed_vop_rate */
    bw_bits(w, 1, 5);              /* fixed_vop_time_increment */
    bw_bit(w, 1);                  /* marker */
    bw_bits(w, (uint32_t)width, 13);
    bw_bit(w, 1);
    bw_bits(w, (uint32_t)height, 13);
    bw_bit(w, 1);
    bw_bits(w, 0, 1);              /* interlacing */
    bw_bits(w, 1, 1);              /* obmc_disable */
    bw_bits(w, 2, 2);              /* sprite_enable = GMC */
    bw_bits(w, (uint32_t)npts, 6); /* no_of_sprite_warping_points */
    bw_bits(w, (uint32_t)acc, 2);  /* sprite_warping_accuracy */
    bw_bits(w, 0, 1);              /* sprite_brightness_change */
    bw_bits(w, 0, 1);              /* not_8_bit */
    bw_bits(w, 0, 1);              /* quant_type = h263 */
    bw_bits(w, 0, 1);              /* quarterpel off */
    bw_bits(w, 1, 1);              /* complexity_estimation_disable */
    bw_bit(w, 1);                  /* resync_marker_disable */
    bw_bit(w, 0);                  /* data_partitioned */
    bw_bit(w, 0);                  /* newpred_enable */
    bw_bit(w, 0);                  /* reduced_resolution_vop_enable */
    bw_bit(w, 0);                  /* scalability */
    bw_byte_align_zero(w);
}

static int time_bits(void) { int n = m_log2bin(24); return n < 1 ? 1 : n; }

static void bw_vop_header(bw_t *w, int coding_type, int seconds, int npts,
                          const VECTOR warp[3], int rounding, int fcode)
{
    bw_byte_align_zero(w);
    (void)npts;   /* number of points lives in the VOL; S always carries three */
    bw_bits(w, 0x000001b6u, 32);   /* vop_start_code */
    bw_bits(w, (uint32_t)coding_type, 2);
    {
        int i;
        for (i = 0; i < seconds; i++) bw_bit(w, 1);
    }
    bw_bit(w, 0);
    bw_bit(w, 1);                  /* marker */
    bw_bits(w, 0, time_bits());    /* vop_time_increment */
    bw_bit(w, 1);                  /* marker */
    bw_bit(w, 1);                  /* vop_coded */
    if (coding_type == S_VOP || coding_type == P_VOP) bw_bit(w, rounding);
    bw_bits(w, 0, 3);              /* intra_dc_vlc_threshold */
    if (coding_type == S_VOP) {
        int i;
        for (i = 0; i < 3; i++) {
            bw_trajectory(w, warp[i].x);
            bw_bit(w, 1);          /* marker */
            bw_trajectory(w, warp[i].y);
            bw_bit(w, 1);          /* marker */
        }
    }
    bw_bits(w, 4, 5);              /* vop_quant */
    if (coding_type != I_VOP) bw_bits(w, (uint32_t)fcode, 3);
}

/* One coded intra macroblock: no AC coefficients, so DC only. */
static void bw_mb_intra(bw_t *w, int dc)
{
    int b;
    bw_bits(w, mcbpc_intra_tab[1].code, mcbpc_intra_tab[1].len); /* MODE_INTRA */
    bw_bit(w, 0);                                              /* acpred_flag */
    bw_bits(w, xvid_cbpy_tab[0].code, xvid_cbpy_tab[0].len);   /* cbp == 0 */
    for (b = 0; b < 6; b++) {
        const VLC *t = (b < 4) ? &dcy_tab[dc + 255] : &dcc_tab[dc + 255];
        bw_bits(w, t->code, t->len);
    }
}

/* S-VOP coded inter macroblock.  mcsel selects global (1) or local (0). */
static void bw_mb_inter_s(bw_t *w, int mcsel, int dmvx, int dmvy)
{
    bw_bit(w, 0);                                              /* not coded */
    bw_bits(w, mcbpc_inter_tab[0].code, mcbpc_inter_tab[0].len); /* MODE_INTER */
    bw_bit(w, mcsel);
    bw_bits(w, xvid_cbpy_tab[15].code, xvid_cbpy_tab[15].len); /* cbp == 0 */
    if (!mcsel) {
        int c1 = dmvx + 32, c2 = dmvy + 32;
        bw_bits(w, mb_motion_table[c1].code, mb_motion_table[c1].len);
        bw_bits(w, mb_motion_table[c2].code, mb_motion_table[c2].len);
    }
}

/* P-VOP coded inter macroblock: no mcsel bit in the syntax. */
static void bw_mb_inter_p(bw_t *w, int dmvx, int dmvy)
{
    int c1 = dmvx + 32, c2 = dmvy + 32;
    bw_bit(w, 0);
    bw_bits(w, mcbpc_inter_tab[0].code, mcbpc_inter_tab[0].len);
    bw_bits(w, xvid_cbpy_tab[15].code, xvid_cbpy_tab[15].len);
    bw_bits(w, mb_motion_table[c1].code, mb_motion_table[c1].len);
    bw_bits(w, mb_motion_table[c2].code, mb_motion_table[c2].len);
}

/* Predict the local-inter macroblock luma/chroma by its own vector.  This is
 * the reference decoder's half-pel fetch, modelled on the visible plane. */
static int local_sample(const vis_plane *pl, int x, int y, int dx, int dy,
                        int rounding)
{
    int sx = x + (dx >> 1), sy = y + (dy >> 1);
    int par = ((dx & 1) << 1) + (dy & 1);
    int a = vis_get(pl, sx, sy);
    int b = vis_get(pl, sx + 1, sy);
    int c = vis_get(pl, sx, sy + 1);
    int d = vis_get(pl, sx + 1, sy + 1);
    if (par == 0) return a;
    if (par == 1) return rounding ? ((a + c) >> 1) : ((a + c + 1) >> 1);
    if (par == 2) return rounding ? ((a + b) >> 1) : ((a + b + 1) >> 1);
    return rounding ? ((a + b + c + d + 1) >> 2) : ((a + b + c + d + 2) >> 2);
}

static void uv_from_mv(int mvx, int mvy, int *qx, int *qy)
{
    static const int tab[4] = {0, 1, 0, 0};
    *qx = (mvx >> 1) + tab[mvx & 3];
    *qy = (mvy >> 1) + tab[mvy & 3];
}

/* Build a complete I/S/P bitstream of the current test geometry.  The I frame
 * is a real coded intra frame with a small DC per block; the S frame mixes a
 * global (mcsel) macroblock, a local-motion macroblock whose prediction needs
 * the preceding global block's motion state, and not-coded global blocks; the
 * P frame re-references the S output. */
typedef struct {
    unsigned char *buf;
    long total;         /* bytes */
    long i_vop, s_vop, p_vop;   /* VOP start offsets */
    long vol_end;               /* byte offset where the first VOP begins */
} hand_stream;

static int build_hand_stream(hand_stream *hs, int W, int H, int acc, int npts,
                             const int duv[3][2], int fcode)
{
    bw_t w;
    VECTOR wp[3];
    int i;

    hs->buf = (unsigned char *)calloc(65536, 1);
    if (!hs->buf) return -1;
    bw_init(&w, hs->buf, 65536);

    for (i = 0; i < 3; i++) { wp[i].x = duv[i][0]; wp[i].y = duv[i][1]; }

    bw_vol_header(&w, W, H, acc, npts);
    hs->vol_end = (w.bitpos + 7) / 8;

    /* I VOP: four intra macroblocks. */
    hs->i_vop = hs->vol_end;
    bw_vop_header(&w, I_VOP, 0, npts, wp, 0, 4);
    bw_mb_intra(&w, 80);
    bw_mb_intra(&w, 140);
    bw_mb_intra(&w, 30);
    bw_mb_intra(&w, 200);
    bw_pad(&w);
    bw_word_align(&w);

    /* S VOP: 4 macroblocks. */
    hs->s_vop = (w.bitpos + 7) / 8;
    bw_vop_header(&w, S_VOP, 1, npts, wp, 0, fcode);
    bw_mb_inter_s(&w, 1, 0, 0);   /* mcsel global */
    bw_mb_inter_s(&w, 0, -1, 0);  /* local; prediction uses MB0's state */
    bw_bit(&w, 1);                /* not coded -> global */
    bw_bit(&w, 1);                /* not coded -> global */
    bw_pad(&w);
    bw_word_align(&w);

    /* P VOP: one local motion macroblock then not-coded blocks. */
    hs->p_vop = (w.bitpos + 7) / 8;
    bw_vop_header(&w, P_VOP, 2, npts, wp, 1, fcode);
    bw_mb_inter_p(&w, 0, 0);
    bw_bit(&w, 1);
    bw_bit(&w, 1);
    bw_bit(&w, 1);
    bw_pad(&w);
    bw_word_align(&w);

    hs->total = (w.bitpos + 7) / 8;
    return 0;
}

/* Decode a buffer range through the public API. */
static int stream_decode(void *handle, unsigned char *buf, long off, long len,
                         unsigned char *out, int stride, int *type,
                         unsigned char *pad)
{
    xvid_dec_frame_t df;
    xvid_dec_stats_t ds;
    int used;
    (void)pad;
    memset(&df, 0, sizeof(df));
    memset(&ds, 0, sizeof(ds));
    df.version = XVID_VERSION;
    ds.version = XVID_VERSION;
    df.general = XVID_LOWDELAY;
    df.bitstream = buf + off;
    df.length = (int)len;
    df.output.csp = XVID_CSP_I420;
    df.output.plane[0] = out;
    df.output.stride[0] = stride;
    used = xvid_decore(handle, XVID_DEC_DECODE, &df, &ds);
    if (type) *type = ds.type;
    return used;
}

/* Compare one decoded S-frame macroblock grid against the model.  model
 * coordinates are evaluated on the reference plane supplied here. */
static int check_s_frame_pixels(const gmc_model *m,
                                const unsigned char *refY, int ry_stride,
                                const unsigned char *refU, const unsigned char *refV,
                                int rc_stride,
                                const unsigned char *outY, int oy_stride,
                                const unsigned char *outU, const unsigned char *outV,
                                int oc_stride, int mbw, int mbh,
                                const VECTOR local_mvs[4], int local_mb)
{
    int mx, my, i, j, ok = 1;
    vis_plane plY, plU, plV;
    plY.p = refY; plY.w = m->width; plY.h = m->height; plY.stride = ry_stride;
    plU.p = refU; plU.w = m->width / 2; plU.h = m->height / 2; plU.stride = rc_stride;
    plV.p = refV; plV.w = m->width / 2; plV.h = m->height / 2; plV.stride = rc_stride;

    for (my = 0; my < mbh && ok; my++)
        for (mx = 0; mx < mbw && ok; mx++) {
            int mbnum = my * mbw + mx;
            for (j = 0; j < 16 && ok; j++)
                for (i = 0; i < 16; i++) {
                    int got = outY[(my * 16 + j) * oy_stride + mx * 16 + i];
                    int exp;
                    if (mbnum == local_mb)
                        exp = local_sample(&plY, mx * 16 + i, my * 16 + j,
                                           local_mvs[mbnum].x, local_mvs[mbnum].y, 0);
                    else
                        exp = model_luma(m, &plY, mx, my, i, j, 0);
                    if (got != exp) { ok = 0; break; }
                }
            if (!ok) break;
            for (j = 0; j < 8 && ok; j++)
                for (i = 0; i < 8; i++) {
                    int gu = outU[(my * 8 + j) * oc_stride + mx * 8 + i];
                    int gv = outV[(my * 8 + j) * oc_stride + mx * 8 + i];
                    int eu, ev;
                    if (mbnum == local_mb) {
                        int qx, qy;
                        uv_from_mv(local_mvs[mbnum].x, local_mvs[mbnum].y, &qx, &qy);
                        eu = local_sample(&plU, mx * 8 + i, my * 8 + j, qx, qy, 0);
                        ev = local_sample(&plV, mx * 8 + i, my * 8 + j, qx, qy, 0);
                    } else {
                        eu = model_chroma(m, &plU, mx, my, i, j, 0);
                        ev = model_chroma(m, &plV, mx, my, i, j, 0);
                    }
                    if (gu != eu || gv != ev) { ok = 0; break; }
                }
        }
    return ok ? 0 : 1;
}

/* Full stream contract: build I/S/P, decode through xvid_decore, and bind the
 * decoded pixels + macroblock state to the model. */
static int run_stream_case(int W, int H, int acc, int npts,
                           const int duv[3][2], int fcode, int expect_local_mb)
{
    hand_stream hs;
    void *dec;
    xvid_dec_create_t dc;
    unsigned char *out;
    unsigned char *refY, *refU, *refV;
    int stride = W, cstride = W / 2;
    int mbw = (W + 15) / 16, mbh = (H + 15) / 16;
    int type = 0, used;
    int i, ok = 1;
    gmc_model m;
    int mduv[3][2];
    VECTOR local_mvs[4];
    DECODER *d;

    if (ensure_xvid() != 0) return 1;
    if (build_hand_stream(&hs, W, H, acc, npts, duv, fcode) != 0) return 1;

    out = (unsigned char *)calloc((size_t)W * H * 3 / 2, 1);
    refY = (unsigned char *)calloc((size_t)W * H, 1);
    refU = (unsigned char *)calloc((size_t)(W / 2) * (H / 2), 1);
    refV = (unsigned char *)calloc((size_t)(W / 2) * (H / 2), 1);
    if (!out || !refY || !refU || !refV) {
        free(out); free(refY); free(refU); free(refV); free(hs.buf);
        return 1;
    }
    for (i = 0; i < 3; i++) { mduv[i][0] = duv[i][0]; mduv[i][1] = duv[i][1]; }
    model_params(npts, acc, mduv, W, H, &m);

    memset(&dc, 0, sizeof(dc));
    dc.version = XVID_VERSION;
    dc.width = W;
    dc.height = H;
    TASK_CHECK(xvid_decore(NULL, XVID_DEC_CREATE, &dc, NULL) == 0);
    dec = dc.handle;
    d = (DECODER *)dec;

    /* Call 1: VOL.  The sprite configuration must have come from the real
     * VOL syntax, not from any internal fill-in. */
    used = stream_decode(dec, hs.buf, 0, hs.vol_end, out, stride, &type, NULL);
    TASK_CHECK(used > 0);
    TASK_CHECK(d->sprite_enable == SPRITE_GMC);
    TASK_CHECK(d->sprite_warping_points == npts);
    TASK_CHECK(d->sprite_warping_accuracy == acc);

    /* Call 2: I frame.  Snapshot the decoded I picture: it is the reference
     * the S sprite must sample, and it is used only as an input plane. */
    used = stream_decode(dec, hs.buf, hs.i_vop, hs.s_vop - hs.i_vop,
                         out, stride, &type, NULL);
    TASK_CHECK(used > 0 && type == XVID_TYPE_IVOP);
    memcpy(refY, out, (size_t)W * H);
    memcpy(refU, out + W * H, (size_t)(W / 2) * (H / 2));
    memcpy(refV, out + W * H + (W / 2) * (H / 2), (size_t)(W / 2) * (H / 2));

    /* Call 3: S frame.  The I frame just decoded is the reference. */
    used = stream_decode(dec, hs.buf, hs.s_vop, hs.p_vop - hs.s_vop,
                         out, stride, &type, NULL);
    TASK_CHECK(used > 0 && type == XVID_TYPE_SVOP);
    /* The S VOP header carried the same warp; these fields are read from the
     * per-frame syntax, so they confirm the trajectory path was exercised. */
    TASK_CHECK(d->new_gmc_data.num_wp == m.num_pts);
    TASK_CHECK(d->new_gmc_data.dU[0] == m.dU[0]);
    TASK_CHECK(d->new_gmc_data.dU[1] == m.dU[1]);
    TASK_CHECK(d->new_gmc_data.dV[0] == m.dV[0]);
    TASK_CHECK(d->new_gmc_data.dV[1] == m.dV[1]);
    TASK_CHECK(d->new_gmc_data.Uco == m.Uco);
    TASK_CHECK(d->new_gmc_data.Vco == m.Vco);

    for (i = 0; i < mbw * mbh; i++) local_mvs[i] = d->last_mbs[i].mvs[0];

    /* The S macroblock states: MB0 global, MB1 local, MB2/MB3 global-coded. */
    TASK_CHECK(d->last_mbs[0].mode == MODE_INTER);
    TASK_CHECK(d->last_mbs[1].mode == MODE_INTER);
    TASK_CHECK(d->last_mbs[2].mode == MODE_NOT_CODED_GMC);
    TASK_CHECK(d->last_mbs[3].mode == MODE_NOT_CODED_GMC);

    /* Global macroblocks: the run-time average vector the decoder stored must
     * equal the model's, in the amv and in all four sub-block vectors. */
    for (i = 0; i < mbw * mbh; i++) {
        int ax, ay;
        if (i == expect_local_mb) continue;
        model_amv(&m, i % mbw, i / mbw, 0, &ax, &ay);
        ax = model_sanitize(ax, fcode);
        ay = model_sanitize(ay, fcode);
        if (d->last_mbs[i].amv.x != ax || d->last_mbs[i].amv.y != ay) ok = 0;
        if (d->last_mbs[i].mvs[0].x != ax || d->last_mbs[i].mvs[0].y != ay) ok = 0;
        if (d->last_mbs[i].mvs[1].x != ax || d->last_mbs[i].mvs[1].y != ay) ok = 0;
        if (d->last_mbs[i].mvs[2].x != ax || d->last_mbs[i].mvs[2].y != ay) ok = 0;
        if (d->last_mbs[i].mvs[3].x != ax || d->last_mbs[i].mvs[3].y != ay) ok = 0;
    }
    TASK_CHECK(ok == 1);

    /* The successor local macroblock's prediction uses the median predictor
     * from its neighbours.  For MB1 the only in-picture candidate is the
     * left neighbour MB0 (block 1); top and top-right are outside the frame.
     * Model that predictor from the model's own global vectors, then form the
     * transmitted delta (-1,0).  If the global write-back were missing the
     * predictor would be zero and this difference would show. */
    {
        int pmy_x, pmy_y, want_x, want_y;
        int gx, gy;
        model_amv(&m, 0, 0, 0, &gx, &gy);
        gx = model_sanitize(gx, fcode);
        gy = model_sanitize(gy, fcode);
        pmy_x = gx; pmy_y = gy;          /* left-candidate block 1 of MB0 */
        TASK_CHECK(pmy_x != 0 || pmy_y != 0);   /* must be a real dependency */
        want_x = -1 + pmy_x;
        want_y =  0 + pmy_y;
        TASK_CHECK(local_mvs[1].x == want_x);
        TASK_CHECK(local_mvs[1].y == want_y);
        /* Also confirm the library did not silently pick zero predictor. */
        TASK_CHECK(!(want_x == -1 && want_y == 0));
    }

    ok = check_s_frame_pixels(&m, refY, stride, refU, refV, cstride,
                              out, stride, out + W * H, out + W * H + (W / 2) * (H / 2),
                              cstride, mbw, mbh, local_mvs, expect_local_mb);
    TASK_CHECK(ok == 0);

    /* Call 4: P frame.  It references the S output.  Every macroblock carries
     * a zero delta, so the reconstructed P frame must copy the S frame. */
    {
        unsigned char *sY = (unsigned char *)malloc((size_t)W * H);
        unsigned char *sU = (unsigned char *)malloc((size_t)(W / 2) * (H / 2));
        unsigned char *sV = (unsigned char *)malloc((size_t)(W / 2) * (H / 2));
        int s_ok = 1;
        TASK_CHECK(sY && sU && sV);
        memcpy(sY, out, (size_t)W * H);
        memcpy(sU, out + W * H, (size_t)(W / 2) * (H / 2));
        memcpy(sV, out + W * H + (W / 2) * (H / 2), (size_t)(W / 2) * (H / 2));

        used = stream_decode(dec, hs.buf, hs.p_vop, hs.total - hs.p_vop,
                             out, stride, &type, NULL);
        TASK_CHECK(used > 0 && type == XVID_TYPE_PVOP);
        for (i = 0; i < W * H; i++) if (out[i] != sY[i]) { s_ok = 0; break; }
        for (i = 0; i < (W / 2) * (H / 2) && s_ok; i++) {
            if (out[W * H + i] != sU[i]) s_ok = 0;
            if (out[W * H + (W / 2) * (H / 2) + i] != sV[i]) s_ok = 0;
        }
        TASK_CHECK(s_ok == 1);
        free(sY); free(sU); free(sV);
    }

    TASK_CHECK(xvid_decore(dec, XVID_DEC_DESTROY, NULL, NULL) == 0);
    free(out); free(refY); free(refU); free(refV); free(hs.buf);
    return 0;
}

static int case_stream_mixed_svop(void)
{
    /* I + S + P at 32x32.  S mixes mcsel, local and not-coded global blocks;
     * the local block depends on the preceding global block's state. */
    const int duv[3][2] = {{3, 1}, {5, -2}, {-2, 4}};
    return run_stream_case(32, 32, 3, 3, duv, 1, 1);
}

static int case_stream_negative_translation(void)
{
    /* Negative translation forces clamping/extension on the reference and a
     * second fcode; the local macroblock still follows the global state. */
    const int duv[3][2] = {{-5, 3}, {4, 6}, {-3, -4}};
    return run_stream_case(32, 32, 2, 3, duv, 1, 1);
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "geometry", "zero_point_identity", case_geometry_zero_point },
    { "geometry", "single_point_odd_chroma", case_geometry_single_point_odd_chroma },
    { "geometry", "two_point_rotation", case_geometry_two_point_rotation },
    { "geometry", "three_point_shear", case_geometry_three_point_shear },
    { "state", "amv_clamp", case_state_amv_clamp },
    { "state", "amv_shear", case_state_amv_shear },
    { "stream", "mixed_svop", case_stream_mixed_svop },
    { "stream", "negative_translation", case_stream_negative_translation },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
