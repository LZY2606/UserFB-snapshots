/*
 * tests/deblock_ref.h — independent whole-picture deblocking reference.
 *
 * This module is a from-scratch, coordinate-grid description of the
 * H.264/AVC in-loop deblocking filter (ITU-T Rec. H.264, section 8.7 and
 * the tables annexed to it).  It is used by tests/deblock_contract.c to
 * check the portable C path in src/h264bsd_deblocking.c through the real
 * h264bsdFilterPicture(image_t*, mbStorage_t*) entry point.
 *
 * Independence rules followed here:
 *   - All geometry is expressed in NATURAL raster coordinates: luma pixels
 *     (x,y) and natural 4x4 block positions (r,c) inside a macroblock with
 *     r=0 the top block row and c=0 the left block column.  There is no
 *     macroblock decoding-order permutation in this file; the test input
 *     adapter in deblock_contract.c owns the translation to the internal
 *     mbStorage_t block numbering.
 *   - The standard tables below are re-typed from the specification
 *     (Alpha/Beta 52-entry tables and the tC0 triplets of Table 8-16/8-17
 *     in ITU-T H.264, and the chroma QP mapping QpC of Table 8-14).  They
 *     are deliberately separate arrays with ref_ prefixes; this file does
 *     not include or reference the production alphas/betas/tc0/QpC tables
 *     or any production filter macro.
 *   - Filter arithmetic is re-implemented from the standard's filter
 *     equations with explicit integer rounding and explicit 0..255
 *     clamping; no output hash from the library is used as an answer.
 *
 * The traversal order is the one the contract guards: macroblocks in raster
 * order; inside every macroblock each group of four luma rows is processed
 * as "all vertical 4-pixel edges first, then the horizontal edge(s) of
 * that row group", with every update committed in place so a later
 * horizontal filter reads pixels already written by the vertical pass (and
 * by earlier row groups / earlier macroblocks).  The chroma traversal
 * follows the same in-place schedule on the 4:2:0 planes.
 *
 * The module is header-only (static functions) so the fixed task_support
 * build line that compiles tests/deblock_contract.c alone picks it up.
 * A standalone translation unit tests/deblock_ref.c exists for
 * compile-checking the module by itself.
 */
#ifndef DEBLOCK_REF_H
#define DEBLOCK_REF_H

#include <stdint.h>
#include <stddef.h>

/* ------------------------------------------------------------------ */
/* Standard tables, re-typed from ITU-T H.264.                        */
/* Index convention used by this decoder family (and mirrored here):   */
/*   indexA = Clip3(0, 51, qp_for_alpha_tc0 + filterOffsetA)          */
/*   indexB = Clip3(0, 51, qp_for_beta       + filterOffsetB)          */
/* where filterOffsetA/B are the slice offsets already doubled         */
/* (slice_alpha_c0_offset_div2 * 2, slice_beta_offset_div2 * 2).       */
/* For luma qp_for_* is the luma QP; for chroma it is QpC(clipped     */
/* luma QP + chromaQpIndexOffset), mapped per side before averaging.   */
/* ------------------------------------------------------------------ */

/* Alpha table (standard Table for Alpha), indexed 0..51. */
static const unsigned char ref_alpha[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    4, 4, 5, 6, 7, 8, 9, 10, 12, 13, 15, 17, 20, 22, 25, 28,
    32, 36, 40, 45, 50, 56, 63, 71, 80, 90, 101, 113, 127, 144,
    162, 182, 203, 226, 255, 255
};

/* Beta table (standard Table for Beta), indexed 0..51. */
static const unsigned char ref_beta[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 6, 6, 7, 7, 8, 8,
    9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15,
    16, 16, 17, 17, 18, 18
};

/* tC0 table: ref_tc0[indexA][bS-1] for boundary strength bS = 1,2,3.
 * bS == 4 uses the strong filter and no tC0 value. */
static const unsigned char ref_tc0[52][3] = {
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,1},{0,0,1},{0,0,1},{0,0,1},{0,1,1},{0,1,1},{1,1,1},
    {1,1,1},{1,1,1},{1,1,1},{1,1,2},{1,1,2},{1,1,2},{1,1,2},{1,2,3},
    {1,2,3},{2,2,3},{2,2,4},{2,3,4},{2,3,4},{3,3,5},{3,4,6},{3,4,6},
    {4,5,7},{4,5,8},{4,6,9},{5,7,10},{6,8,11},{6,8,13},{7,10,14},
    {8,11,16},{9,12,18},{10,13,20},{11,15,23},{13,17,25}
};

/* Chroma QP mapping QpC (standard Table 8-14 / the chroma QP mapping),
 * indexed by Clip3(0,51, QP_Y + chroma_qp_index_offset).  Exactly 52
 * entries for QP_Y 0..51. */
static const unsigned char ref_qp_c[52] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,
    20,21,22,23,24,25,26,27,28,29,29,30,31,32,32,33,34,34,35,35,
    36,36,37,37,37,37,38,38,38,39,39,39
};

/* ------------------------------------------------------------------ */
/* Natural-coordinate grid description.                                */
/* ------------------------------------------------------------------ */

/* One natural 4x4 luma block inside a macroblock.  Coordinates are the
 * raster position (r,c) of the block within its MB, NOT the decoder's
 * residual-block order.  ref_tag is the identity of the reference
 * storage: equal tags mean the same real reference picture buffer;
 * different tags mean different storages even if a refPic number happens
 * to be equal. */
typedef struct {
    int coeff;      /* 1 if the block has any non-zero residual coeff */
    int mv_h;       /* horizontal MV component in quarter-luma-pel units */
    int mv_v;       /* vertical MV component in quarter-luma-pel units */
    int ref_tag;    /* reference storage identity */
} ref_nb_t;

typedef struct {
    int intra;          /* 1 for any intra MB type (mbType > 5) */
    int part;           /* production mbType_e for the adapter only; the
                         * reference strength model ignores partition
                         * shortcuts and reads the natural block data */
    int slice_id;       /* sliceId used for cross-slice edge gating */
    int idc;            /* disableDeblockingFilterIdc: 0/1/2 */
    int off_a;          /* filterOffsetA (doubled slice alpha offset) */
    int off_b;          /* filterOffsetB (doubled slice beta offset) */
    unsigned qp_y;      /* luma QP of this macroblock */
    int chroma_off;     /* chromaQpIndexOffset (PPS level) */
    ref_nb_t nb[4][4];  /* natural raster 4x4 blocks, [row][col] */
} ref_mb_t;

typedef struct {
    unsigned wmb;       /* picture width  in macroblocks */
    unsigned hmb;       /* picture height in macroblocks */
    uint8_t *y;         /* luma plane,  stride wmb*16 bytes */
    uint8_t *cb;        /* Cb plane,     stride wmb*8  bytes */
    uint8_t *cr;        /* Cr plane,     stride wmb*8  bytes */
    ref_mb_t *mb;       /* wmb*hmb descriptors in raster order */
} ref_grid_t;

typedef struct {
    unsigned alpha;
    unsigned beta;
    const unsigned char *tc; /* points at ref_tc0[indexA] (3 triplet) */
} ref_thr_t;

enum { REF_EDGE_TOP = 0, REF_EDGE_LEFT = 1, REF_EDGE_INNER = 2 };

/* ------------------------------------------------------------------ */
/* Small helpers (deliberately not the production CLIP3/ABS macros).    */
/* ------------------------------------------------------------------ */

static int ref_iabs(int v) { return v < 0 ? -v : v; }

static int ref_clamp52(int v) {
    if (v < 0) return 0;
    if (v > 51) return 51;
    return v;
}

static uint8_t ref_store8(int v) { return (uint8_t)(unsigned)v; }

static uint8_t ref_clip_byte(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

/* Boundary strength rule for one edge between two natural 4x4 blocks,
 * expressed straight from the H.264 strength decision (coeff => 2;
 * otherwise different reference storage or a >=4 quarter-pel component
 * difference => 1; otherwise 0).  The production code uses the same
 * thresholds (|MV diff| >= 4 in quarter-pel units). */
static unsigned ref_strength_inter(const ref_nb_t *a, const ref_nb_t *b) {
    if (a->coeff || b->coeff) return 2;
    if (a->ref_tag != b->ref_tag) return 1;
    if (ref_iabs(a->mv_h - b->mv_h) >= 4) return 1;
    if (ref_iabs(a->mv_v - b->mv_v) >= 4) return 1;
    return 0;
}

/* Compute the natural bS grid of one macroblock.  bs[r][c][REF_EDGE_TOP]
 * is the strength of the horizontal edge immediately above natural block
 * (r,c) (r=0 -> MB top outer edge); bs[r][c][REF_EDGE_LEFT] is the
 * vertical edge immediately left of (r,c) (c=0 -> MB left outer edge).
 * flags use the same bit meaning as the library: bit0 inner, bit1 top,
 * bit2 left (we return the three booleans through *f_*). */
static void ref_boundary_strengths(const ref_grid_t *g, unsigned mi,
        unsigned bs[4][4][2],
        int *f_inner, int *f_top, int *f_left) {
    const ref_mb_t *m = &g->mb[mi];
    unsigned mc = mi % g->wmb;
    unsigned mr = mi / g->wmb;
    const ref_mb_t *above = (mr > 0) ? &g->mb[mi - g->wmb] : NULL;
    const ref_mb_t *left  = (mc > 0) ? &g->mb[mi - 1] : NULL;
    int do_inner = (m->idc != 1);
    int do_top   = do_inner && above &&
                   (m->idc != 2 || above->slice_id == m->slice_id);
    int do_left  = do_inner && left &&
                   (m->idc != 2 || left->slice_id == m->slice_id);
    unsigned r, c;

    *f_inner = do_inner;
    *f_top = do_top;
    *f_left = do_left;

    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            bs[r][c][REF_EDGE_TOP] = bs[r][c][REF_EDGE_LEFT] = 0;

    /* Outer top segments: one per natural block column c. */
    if (do_top) {
        if (m->intra || above->intra) {
            for (c = 0; c < 4; c++) bs[0][c][REF_EDGE_TOP] = 4;
        } else {
            for (c = 0; c < 4; c++)
                bs[0][c][REF_EDGE_TOP] =
                    ref_strength_inter(&m->nb[0][c], &above->nb[3][c]);
        }
    }

    /* Outer left segments: one per natural block row r. */
    if (do_left) {
        if (m->intra || left->intra) {
            for (r = 0; r < 4; r++) bs[r][0][REF_EDGE_LEFT] = 4;
        } else {
            for (r = 0; r < 4; r++)
                bs[r][0][REF_EDGE_LEFT] =
                    ref_strength_inter(&m->nb[r][0], &left->nb[r][3]);
        }
    }

    /* Inner edges inside this MB.  An intra MB forces bS=3 on every
     * internal edge; an inter MB is evaluated block-pair by block-pair in
     * natural coordinates (the partition shortcut branches in the
     * production code only omit MV/ref checks on edges that stay inside a
     * partition, where the adapter fills identical motion/ref data). */
    if (do_inner) {
        if (m->intra) {
            for (r = 1; r < 4; r++)
                for (c = 0; c < 4; c++)
                    bs[r][c][REF_EDGE_TOP] = 3;
            for (r = 0; r < 4; r++)
                for (c = 1; c < 4; c++)
                    bs[r][c][REF_EDGE_LEFT] = 3;
        } else {
            for (r = 1; r < 4; r++)
                for (c = 0; c < 4; c++)
                    bs[r][c][REF_EDGE_TOP] =
                        ref_strength_inter(&m->nb[r][c], &m->nb[r-1][c]);
            for (r = 0; r < 4; r++)
                for (c = 1; c < 4; c++)
                    bs[r][c][REF_EDGE_LEFT] =
                        ref_strength_inter(&m->nb[r][c], &m->nb[r][c-1]);
        }
    }
}

/* Threshold sets for one MB, luma.  Outer-edge indices average the two
 * side QPs with rounding (qp+qpN+1)>>1 and then apply THIS MB's slice
 * offsets — matching the grid rule of the portable decoder. */
static void ref_luma_thresholds(const ref_mb_t *m, const ref_mb_t *nb_top,
        const ref_mb_t *nb_left, int do_top, int do_left,
        ref_thr_t th[3]) {
    unsigned qp = m->qp_y;
    int ia = ref_clamp52((int)qp + m->off_a);
    int ib = ref_clamp52((int)qp + m->off_b);

    th[REF_EDGE_INNER].alpha = ref_alpha[ia];
    th[REF_EDGE_INNER].beta  = ref_beta[ib];
    th[REF_EDGE_INNER].tc    = ref_tc0[ia];

    if (do_top && nb_top) {
        if (nb_top->qp_y != qp) {
            unsigned qav = (qp + nb_top->qp_y + 1u) >> 1;
            ia = ref_clamp52((int)qav + m->off_a);
            ib = ref_clamp52((int)qav + m->off_b);
        }
        th[REF_EDGE_TOP].alpha = ref_alpha[ia];
        th[REF_EDGE_TOP].beta  = ref_beta[ib];
        th[REF_EDGE_TOP].tc    = ref_tc0[ia];
    } else {
        th[REF_EDGE_TOP] = th[REF_EDGE_INNER];
    }

    if (do_left && nb_left) {
        if (nb_left->qp_y != qp) {
            unsigned qav = (qp + nb_left->qp_y + 1u) >> 1;
            ia = ref_clamp52((int)qav + m->off_a);
            ib = ref_clamp52((int)qav + m->off_b);
        }
        th[REF_EDGE_LEFT].alpha = ref_alpha[ia];
        th[REF_EDGE_LEFT].beta  = ref_beta[ib];
        th[REF_EDGE_LEFT].tc    = ref_tc0[ia];
    } else {
        th[REF_EDGE_LEFT] = th[REF_EDGE_INNER];
    }
}

/* Chroma thresholds.  The mandated order is: clip each side's luma QP
 * with the chroma offset, map EACH side through QpC separately, then
 * take the rounded average of the mapped values, and only then add the
 * filter offsets and index alpha/beta/tc0.  Averaging the luma QPs before
 * the QpC mapping is the degeneracy the contract tests must catch. */
static void ref_chroma_thresholds(const ref_mb_t *m, const ref_mb_t *nb_top,
        const ref_mb_t *nb_left, int do_top, int do_left,
        ref_thr_t th[3]) {
    unsigned qpc = ref_qp_c[ref_clamp52((int)m->qp_y + m->chroma_off)];
    int ia = ref_clamp52((int)qpc + m->off_a);
    int ib = ref_clamp52((int)qpc + m->off_b);

    th[REF_EDGE_INNER].alpha = ref_alpha[ia];
    th[REF_EDGE_INNER].beta  = ref_beta[ib];
    th[REF_EDGE_INNER].tc    = ref_tc0[ia];

    if (do_top && nb_top) {
        if (nb_top->qp_y != m->qp_y) {
            unsigned qpcn = ref_qp_c[ref_clamp52(
                (int)nb_top->qp_y + m->chroma_off)];
            unsigned qav = (qpc + qpcn + 1u) >> 1;
            ia = ref_clamp52((int)qav + m->off_a);
            ib = ref_clamp52((int)qav + m->off_b);
        }
        th[REF_EDGE_TOP].alpha = ref_alpha[ia];
        th[REF_EDGE_TOP].beta  = ref_beta[ib];
        th[REF_EDGE_TOP].tc    = ref_tc0[ia];
    } else {
        th[REF_EDGE_TOP] = th[REF_EDGE_INNER];
    }

    if (do_left && nb_left) {
        if (nb_left->qp_y != m->qp_y) {
            unsigned qpcn = ref_qp_c[ref_clamp52(
                (int)nb_left->qp_y + m->chroma_off)];
            unsigned qav = (qpc + qpcn + 1u) >> 1;
            ia = ref_clamp52((int)qav + m->off_a);
            ib = ref_clamp52((int)qav + m->off_b);
        }
        th[REF_EDGE_LEFT].alpha = ref_alpha[ia];
        th[REF_EDGE_LEFT].beta  = ref_beta[ib];
        th[REF_EDGE_LEFT].tc    = ref_tc0[ia];
    } else {
        th[REF_EDGE_LEFT] = th[REF_EDGE_INNER];
    }
}

/* ------------------------------------------------------------------ */
/* Luma edge filters.  Coordinate convention: the edge separates the  */
/* column/row at edge coordinate - 1 (the p side) from the coordinate */
/* itself (the q side).  Every update is committed to the shared plane */
/* immediately so later passes observe it.                             */
/* ------------------------------------------------------------------ */

/* Vertical luma edge, four rows starting at (x, y0); x is the q0 column
 * (first column right of the edge), y0 the first row of the 4-row segment. */
static void ref_luma_vertical(uint8_t *plane, unsigned stride,
        int x, int y0, unsigned bS, const ref_thr_t *t) {
    int row;
    for (row = 0; row < 4; row++) {
        uint8_t *d = plane + (unsigned)(y0 + row) * stride + (unsigned)x;
        int p1 = d[-2], p0 = d[-1], q0 = d[0], q1 = d[1];
        int alpha = (int)t->alpha, beta = (int)t->beta;

        if (!(ref_iabs(p0 - q0) < alpha &&
              ref_iabs(p1 - p0) < beta &&
              ref_iabs(q1 - q0) < beta))
            continue;

        if (bS < 4) {
            int tc = (int)t->tc[bS - 1];
            int tmp = tc;
            int p2 = d[-3], q2 = d[2];
            int val, delta;

            if (ref_iabs(p2 - p0) < beta) {
                val = (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1;
                d[-2] = ref_store8(p1 + (val < -tc ? -tc :
                                         (val > tc ? tc : val)));
                tmp++;
            }
            if (ref_iabs(q2 - q0) < beta) {
                val = (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1;
                d[1] = ref_store8(q1 + (val < -tc ? -tc :
                                        (val > tc ? tc : val)));
                tmp++;
            }

            val = (((q0 - p0) << 2) + (p1 - q1) + 4) >> 3;
            delta = val < -tmp ? -tmp : (val > tmp ? tmp : val);
            d[-1] = ref_clip_byte(p0 + delta);
            d[0]  = ref_clip_byte(q0 - delta);
        } else {
            int tmp_flag = (ref_iabs(p0 - q0) < ((alpha >> 2) + 2));
            int p2 = d[-3], q2 = d[2];
            int tmp;

            if (tmp_flag && ref_iabs(p2 - p0) < beta) {
                int p3 = d[-4];
                tmp = p1 + p0 + q0;
                d[-1] = ref_store8((p2 + 2 * tmp + q1 + 4) >> 3);
                d[-2] = ref_store8((p2 + tmp + 2) >> 2);
                d[-3] = ref_store8((2 * p3 + 3 * p2 + tmp + 4) >> 3);
            } else {
                d[-1] = ref_store8((2 * p1 + p0 + q1 + 2) >> 2);
            }

            if (tmp_flag && ref_iabs(q2 - q0) < beta) {
                int q3 = d[3];
                tmp = p0 + q0 + q1;
                d[0] = ref_store8((p1 + 2 * tmp + q2 + 4) >> 3);
                d[1] = ref_store8((tmp + q2 + 2) >> 2);
                d[2] = ref_store8((2 * q3 + 3 * q2 + tmp + 4) >> 3);
            } else {
                d[0] = ref_store8((2 * q1 + q0 + p1 + 2) >> 2);
            }
        }
    }
}

/* Horizontal luma edge: edge separates row y-1 (p) from row y (q),
 * columns x0..x0+ncols-1.  ncols is 16 for a whole-MB-width batched
 * call or 4 for one 4-column segment. */
static void ref_luma_horizontal(uint8_t *plane, unsigned stride,
        int y, int x0, unsigned ncols, unsigned bS, const ref_thr_t *t) {
    unsigned j;
    for (j = 0; j < ncols; j++) {
        uint8_t *d = plane + (unsigned)y * stride + (unsigned)(x0 + (int)j);
        int p1 = d[-2 * (int)stride], p0 = d[-(int)stride];
        int q0 = d[0], q1 = d[(int)stride];
        int alpha = (int)t->alpha, beta = (int)t->beta;

        if (!(ref_iabs(p0 - q0) < alpha &&
              ref_iabs(p1 - p0) < beta &&
              ref_iabs(q1 - q0) < beta))
            continue;

        if (bS < 4) {
            int tc = (int)t->tc[bS - 1];
            int tmp = tc;
            int p2 = d[-3 * (int)stride];
            int q2 = d[2 * (int)stride];
            int val, delta;

            if (ref_iabs(p2 - p0) < beta) {
                val = (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1;
                d[-2 * (int)stride] =
                    ref_store8(p1 + (val < -tc ? -tc :
                                     (val > tc ? tc : val)));
                tmp++;
            }
            if (ref_iabs(q2 - q0) < beta) {
                val = (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1;
                d[(int)stride] =
                    ref_store8(q1 + (val < -tc ? -tc :
                                     (val > tc ? tc : val)));
                tmp++;
            }

            val = (((q0 - p0) << 2) + (p1 - q1) + 4) >> 3;
            delta = val < -tmp ? -tmp : (val > tmp ? tmp : val);
            d[-(int)stride] = ref_clip_byte(p0 + delta);
            d[0] = ref_clip_byte(q0 - delta);
        } else {
            int tmp_flag = (ref_iabs(p0 - q0) < ((alpha >> 2) + 2));
            int p2 = d[-3 * (int)stride];
            int q2 = d[2 * (int)stride];
            int tmp;

            if (tmp_flag && ref_iabs(p2 - p0) < beta) {
                int p3 = d[-4 * (int)stride];
                tmp = p1 + p0 + q0;
                d[-(int)stride] = ref_store8((p2 + 2 * tmp + q1 + 4) >> 3);
                d[-2 * (int)stride] = ref_store8((p2 + tmp + 2) >> 2);
                d[-3 * (int)stride] =
                    ref_store8((2 * p3 + 3 * p2 + tmp + 4) >> 3);
            } else {
                d[-(int)stride] =
                    ref_store8((2 * p1 + p0 + q1 + 2) >> 2);
            }

            if (tmp_flag && ref_iabs(q2 - q0) < beta) {
                int q3 = d[3 * (int)stride];
                tmp = p0 + q0 + q1;
                d[0] = ref_store8((p1 + 2 * tmp + q2 + 4) >> 3);
                d[(int)stride] = ref_store8((tmp + q2 + 2) >> 2);
                d[2 * (int)stride] =
                    ref_store8((2 * q3 + 3 * q2 + tmp + 4) >> 3);
            } else {
                d[0] = ref_store8((2 * q1 + q0 + p1 + 2) >> 2);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Chroma edge filters (4:2:0).  A vertical chroma segment covers two
 * chroma rows; a horizontal segment covers ncols chroma columns (8 for
 * the batched MB-width call, 2 per 4-luma-column segment).            */
/* ------------------------------------------------------------------ */

static void ref_chroma_vertical(uint8_t *plane, unsigned stride,
        int x, int y0, unsigned bS, const ref_thr_t *t) {
    int row;
    for (row = 0; row < 2; row++) {
        uint8_t *d = plane + (unsigned)(y0 + row) * stride + (unsigned)x;
        int p1 = d[-2], p0 = d[-1], q0 = d[0], q1 = d[1];
        int alpha = (int)t->alpha, beta = (int)t->beta;

        if (!(ref_iabs(p0 - q0) < alpha &&
              ref_iabs(p1 - p0) < beta &&
              ref_iabs(q1 - q0) < beta))
            continue;

        if (bS < 4) {
            int tc = (int)t->tc[bS - 1] + 1;
            int val = ((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3);
            int delta = val < -tc ? -tc : (val > tc ? tc : val);
            d[-1] = ref_clip_byte(p0 + delta);
            d[0]  = ref_clip_byte(q0 - delta);
        } else {
            d[-1] = ref_store8((2 * p1 + p0 + q1 + 2) >> 2);
            d[0]  = ref_store8((2 * q1 + q0 + p1 + 2) >> 2);
        }
    }
}

static void ref_chroma_horizontal(uint8_t *plane, unsigned stride,
        int y, int x0, unsigned ncols, unsigned bS, const ref_thr_t *t) {
    unsigned j;
    for (j = 0; j < ncols; j++) {
        uint8_t *d = plane + (unsigned)y * stride + (unsigned)(x0 + (int)j);
        int p1 = d[-2 * (int)stride], p0 = d[-(int)stride];
        int q0 = d[0], q1 = d[(int)stride];
        int alpha = (int)t->alpha, beta = (int)t->beta;

        if (!(ref_iabs(p0 - q0) < alpha &&
              ref_iabs(p1 - p0) < beta &&
              ref_iabs(q1 - q0) < beta))
            continue;

        if (bS < 4) {
            int tc = (int)t->tc[bS - 1] + 1;
            int val = ((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3);
            int delta = val < -tc ? -tc : (val > tc ? tc : val);
            d[-(int)stride] = ref_clip_byte(p0 + delta);
            d[0] = ref_clip_byte(q0 - delta);
        } else {
            d[-(int)stride] = ref_store8((2 * p1 + p0 + q1 + 2) >> 2);
            d[0] = ref_store8((2 * q1 + q0 + p1 + 2) >> 2);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Whole-picture schedule.  Mirrors the mandated submission order:     */
/* MB raster order; per MB, luma row groups of four rows with vertical  */
/* edges first and horizontal edges second; then the two chroma row     */
/* groups with the same ordering and the portable path's edge set       */
/* (chroma vertical edges at MB x=0 and x=4; chroma horizontal edges   */
/* at chroma y=0 and y=4, with 2-column segments carrying the luma      */
/* segment strengths).  All updates are in place on g->y/cb/cr.       */
/* ------------------------------------------------------------------ */

static int ref_grid_has_nonzero_bs(unsigned bs[4][4][2]) {
    unsigned r, c, e;
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            for (e = 0; e < 2; e++)
                if (bs[r][c][e]) return 1;
    return 0;
}

static void ref_run_chroma_plane(uint8_t *C, unsigned cstride,
        unsigned mc, unsigned mr, const unsigned bs[4][4][2],
        const ref_thr_t th[3]) {
    int v;
    for (v = 0; v < 2; v++) {
        int cy0 = (int)(mr * 8 + (unsigned)(4 * v));
        int x_outer = (int)(mc * 8);
        int x_mid = x_outer + 4;
        const ref_thr_t *t_top = (v == 0) ? &th[REF_EDGE_TOP]
                                          : &th[REF_EDGE_INNER];
        unsigned hc[4];
        unsigned c;

        /* Vertical edges at chroma x = MB left (strengths of natural
         * block column c=0, two 2-row chunks per luma block row pair). */
        if (bs[2*v + 0][0][REF_EDGE_LEFT])
            ref_chroma_vertical(C, cstride, x_outer, cy0 + 0,
                    bs[2*v + 0][0][REF_EDGE_LEFT], &th[REF_EDGE_LEFT]);
        if (bs[2*v + 1][0][REF_EDGE_LEFT])
            ref_chroma_vertical(C, cstride, x_outer, cy0 + 2,
                    bs[2*v + 1][0][REF_EDGE_LEFT], &th[REF_EDGE_LEFT]);

        /* Vertical edge at chroma x = MB centre (natural block c=2). */
        if (bs[2*v + 0][2][REF_EDGE_LEFT])
            ref_chroma_vertical(C, cstride, x_mid, cy0 + 0,
                    bs[2*v + 0][2][REF_EDGE_LEFT], &th[REF_EDGE_INNER]);
        if (bs[2*v + 1][2][REF_EDGE_LEFT])
            ref_chroma_vertical(C, cstride, x_mid, cy0 + 2,
                    bs[2*v + 1][2][REF_EDGE_LEFT], &th[REF_EDGE_INNER]);

        /* Horizontal edge at chroma y = cy0 (above luma block row
         * r = 2v), split into four 2-column segments. */
        for (c = 0; c < 4; c++) hc[c] = bs[2*v][c][REF_EDGE_TOP];

        if (hc[0] && hc[0] == hc[1] && hc[1] == hc[2] &&
            hc[2] == hc[3]) {
            ref_chroma_horizontal(C, cstride, cy0, x_outer, 8, hc[0],
                    t_top);
        } else {
            for (c = 0; c < 4; c++)
                if (hc[c])
                    ref_chroma_horizontal(C, cstride, cy0,
                            x_outer + (int)(2 * c), 2, hc[c], t_top);
        }
    }
}

/* Run the complete independent reference on g (planes mutated in place).
 * Returns 0 always; the contract compares bytes itself. */
static void deblock_ref_run(ref_grid_t *g) {
    unsigned mi;
    for (mi = 0; mi < g->wmb * g->hmb; mi++) {
        ref_mb_t *m = &g->mb[mi];
        unsigned mc = mi % g->wmb;
        unsigned mr = mi / g->wmb;
        unsigned lstride = g->wmb * 16;
        unsigned cstride = g->wmb * 8;
        int f_inner, f_top, f_left;
        unsigned bs[4][4][2];
        ref_thr_t lth[3], cth[3];
        const ref_mb_t *nb_top = (mr > 0) ? &g->mb[mi - g->wmb] : NULL;
        const ref_mb_t *nb_left = (mc > 0) ? &g->mb[mi - 1] : NULL;
        unsigned r, c;

        ref_boundary_strengths(g, mi, bs, &f_inner, &f_top, &f_left);

        /* idc == 1 yields flags == 0 in the library and the whole MB is
         * skipped before any strength/threshold work. */
        if (!f_inner) continue;
        if (!ref_grid_has_nonzero_bs(bs)) continue;

        ref_luma_thresholds(m, nb_top, nb_left, f_top, f_left, lth);
        ref_chroma_thresholds(m, nb_top, nb_left, f_top, f_left, cth);

        /* Luma: four 4-row groups; vertical edges then horizontal edge(s)
         * of the same group, all in place. */
        for (r = 0; r < 4; r++) {
            int mb_x = (int)(mc * 16);
            int mb_y = (int)(mr * 16 + 4 * r);

            if (bs[r][0][REF_EDGE_LEFT])
                ref_luma_vertical(g->y, lstride, mb_x, mb_y,
                        bs[r][0][REF_EDGE_LEFT], &lth[REF_EDGE_LEFT]);
            if (bs[r][1][REF_EDGE_LEFT])
                ref_luma_vertical(g->y, lstride, mb_x + 4, mb_y,
                        bs[r][1][REF_EDGE_LEFT], &lth[REF_EDGE_INNER]);
            if (bs[r][2][REF_EDGE_LEFT])
                ref_luma_vertical(g->y, lstride, mb_x + 8, mb_y,
                        bs[r][2][REF_EDGE_LEFT], &lth[REF_EDGE_INNER]);
            if (bs[r][3][REF_EDGE_LEFT])
                ref_luma_vertical(g->y, lstride, mb_x + 12, mb_y,
                        bs[r][3][REF_EDGE_LEFT], &lth[REF_EDGE_INNER]);

            {
                unsigned hc[4];
                for (c = 0; c < 4; c++) hc[c] = bs[r][c][REF_EDGE_TOP];
                if (hc[0] == hc[1] && hc[1] == hc[2] && hc[2] == hc[3]) {
                    if (hc[0]) {
                        const ref_thr_t *t = (r == 0)
                            ? &lth[REF_EDGE_TOP] : &lth[REF_EDGE_INNER];
                        ref_luma_horizontal(g->y, lstride, mb_y, mb_x, 16,
                                hc[0], t);
                    }
                } else {
                    const ref_thr_t *t = (r == 0)
                        ? &lth[REF_EDGE_TOP] : &lth[REF_EDGE_INNER];
                    for (c = 0; c < 4; c++)
                        if (hc[c])
                            ref_luma_horizontal(g->y, lstride, mb_y,
                                    mb_x + (int)(4 * c), 4, hc[c], t);
                }
            }
        }

        /* Chroma Cb and Cr with the same schedule and thresholds. */
        ref_run_chroma_plane(g->cb, cstride, mc, mr, bs, cth);
        ref_run_chroma_plane(g->cr, cstride, mc, mr, bs, cth);
    }
}

#endif /* DEBLOCK_REF_H */
