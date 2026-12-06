/*
 * deblock_ref.h - Independent pixel/coordinate-space reference for the
 * H.264 (ITU-T H.264 / ISO-IEC 14496-10) deblocking filter exercised by
 * src/h264bsd_deblocking.c through h264bsdFilterPicture().
 *
 * This module is deliberately NOT derived from the production expansion
 * tables, threshold arrays or filter macros:
 *
 *  - Every edge is described in natural picture coordinates: macroblock
 *    grid (mx,my) plus the natural raster 4x4 cell (cx,cy) inside the MB
 *    (cell index r = cy*4+cx).  The decoder's internal 4x4 block numbering
 *    (the permutation used by the production strength code) is handled only
 *    by the test input adapter in deblock_contract.c; the reference never
 *    sees it.
 *  - The alpha / beta / tC0 tables below are the normative tables of the
 *    H.264 deblocking process (clause 8.7.2, "Deblocking filter process";
 *    the alpha/beta threshold tables and the tC0 table indexed by indexA
 *    and bS).  They are re-listed here from the standard text on purpose so
 *    the oracle is self-contained; they are not #included from the
 *    production sources.
 *  - The chroma QP mapping DB_QPC is the standard qP_C mapping used when
 *    deriving chroma deblock thresholds (the same mapping as the chroma
 *    quantization parameter table, clause 8.7.2.1 / the chroma QP
 *    derivation).  It is listed independently of h264bsdQpC.
 *  - Filter arithmetic is written from the standard's weak/strong filter
 *    equations in coordinate form.  Integer rounding, shift direction and
 *    the per-line tC adjustment follow the normative integer process; the
 *    reference commits updates in place in the same order the production
 *    pipeline uses (macroblock raster order; inside each MB four 4-pixel
 *    bands, all vertical edges of the band before its horizontal edge;
 *    chroma follows the same two-band structure).  It never snapshots both
 *    directions from the original image.
 *
 * C99 + standard library only.  Included exactly once by
 * tests/deblock_contract.c; all functions are static.
 */
#ifndef TASK_DEBLOCK_REF_H
#define TASK_DEBLOCK_REF_H

#include <stdint.h>
#include <stddef.h>

#define DB_MAX_MBW 8u
#define DB_MAX_MBH 8u
#define DB_MAX_MBS (DB_MAX_MBW * DB_MAX_MBH)

/* Partition class used to describe how the 16 natural 4x4 cells of a MB
 * share motion / reference identity.  The reference strength rule itself is
 * the generic per-cell-pair rule; partition classes only express that cells
 * inside a partition carry identical MV/ref (the test adapter fills them
 * consistently, mirroring the real partition semantics). */
enum {
    DB_P16X16 = 0,   /* one 16x16 partition                 */
    DB_P16X8  = 1,   /* two 16x8 partitions (top/bottom)   */
    DB_P8X16  = 2,   /* two 8x16 partitions (left/right)    */
    DB_P8X8   = 3,   /* four 8x8 -> per-4x4 cell attributes  */
    DB_INTRA  = 4    /* intra MB (strength shortcuts 3/4)   */
};

typedef struct {
    int coeff;       /* nonzero residual-coefficient presence of the cell */
    int mv_h;        /* stored horizontal MV in quarter-luma-sample units */
    int mv_v;        /* stored vertical MV in quarter-luma-sample units */
    int ref_id;      /* identity of the referenced picture (distinct storage) */
} db_cell_t;

typedef struct {
    unsigned slice_id;                 /* mbStorage_t.sliceId */
    unsigned idc;                      /* disableDeblockingFilterIdc 0..2 */
    int off_a;                         /* filterOffsetA (already 2*div2) */
    int off_b;                         /* filterOffsetB */
    unsigned qp_y;                     /* mbStorage_t.qpY as the library sees it */
    int chroma_off;                    /* chromaQpIndexOffset */
    int part;                          /* DB_* partition class */
    db_cell_t cell[16];                /* natural raster order r = cy*4+cx */
} db_mb_t;

typedef struct {
    unsigned mbw, mbh;                 /* picture size in macroblocks */
    unsigned ystride;                  /* luma stride in bytes  = mbw*16 */
    unsigned cstride;                  /* chroma stride in bytes = mbw*8  */
    uint8_t *y;                        /* Y plane,  mbh*16 rows */
    uint8_t *cb;                       /* Cb plane, mbh*8  rows */
    uint8_t *cr;                       /* Cr plane, mbh*8  rows */
    db_mb_t mb[DB_MAX_MBS];
} db_grid_t;

typedef struct {
    unsigned alpha;
    unsigned beta;
    const unsigned *tc0;               /* points at DB_TC0[indexA], [bS-1] */
} db_thr_t;

/* ---- Normative tables re-listed from H.264 clause 8.7.2 ---------------- */

/* alpha as a function of indexA (Table: alpha threshold) */
static const unsigned DB_ALPHA[52] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,4,4,5,6,7,8,9,10,12,13,15,17,20,22,25,28,
    32,36,40,45,50,56,63,71,80,90,101,113,127,144,162,182,203,226,255,255
};

/* beta as a function of indexB */
static const unsigned DB_BETA[52] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,2,2,3,3,3,3,4,4,4,6,6,7,7,8,8,9,9,10,10,
    11,11,12,12,13,13,14,14,15,15,16,16,17,17,18,18
};

/* tC0 as a function of indexA and bS; row i is indexA, column bS-1. */
static const unsigned DB_TC0[52][3] = {
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,1},{0,0,1},{0,0,1},{0,0,1},{0,1,1},{0,1,1},{1,1,1},
    {1,1,1},{1,1,1},{1,1,1},{1,1,2},{1,1,2},{1,1,2},{1,1,2},{1,2,3},
    {1,2,3},{2,2,3},{2,2,4},{2,3,4},{2,3,4},{3,3,5},{3,4,6},{3,4,6},
    {4,5,7},{4,5,8},{4,6,9},{5,7,10},{6,8,11},{6,8,13},{7,10,14},
    {8,11,16},{9,12,18},{10,13,20},{11,15,23},{13,17,25}
};

/* Chroma QP mapping qP_C for luma QP index 0..51 (standard chroma QP
 * table; the deblocker applies chroma_qp_index_offset before this map). */
static const unsigned DB_QPC[52] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,
    28,29,29,30,31,32,32,33,34,34,35,35,36,36,37,37,37,38,38,38,39,39,39,39
};

/* ---- small integer helpers ---------------------------------------------- */

static int db_clampi(int x, int lo, int hi) {
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

static uint8_t db_clip8(int x) {
    if (x < 0) return 0;
    if (x > 255) return 255;
    return (uint8_t)x;
}

static unsigned db_absdiff(int a, int b) {
    int d = a - b;
    return d < 0 ? (unsigned)(-d) : (unsigned)d;
}

static unsigned db_clamp_index(int x) {
    return (unsigned)db_clampi(x, 0, 51);
}

/* ---- threshold derivation (independent re-implementation of the standard
 * index averaging; chroma maps each side BEFORE the rounded average) ------ */

static db_thr_t db_thr_luma_inner(const db_mb_t *m) {
    unsigned ia = db_clamp_index((int)m->qp_y + m->off_a);
    unsigned ib = db_clamp_index((int)m->qp_y + m->off_b);
    db_thr_t t;
    t.alpha = DB_ALPHA[ia];
    t.beta  = DB_BETA[ib];
    t.tc0   = DB_TC0[ia];
    return t;
}

/* Outer (top/left) luma edge of owning MB self vs neighbour nb.  The
 * offsets come from the owning MB, matching the pipeline that filters the
 * edge once from the lower/right MB. */
static db_thr_t db_thr_luma_outer(const db_mb_t *self, const db_mb_t *nb) {
    if (nb->qp_y == self->qp_y)
        return db_thr_luma_inner(self);
    unsigned qp_av = (self->qp_y + nb->qp_y + 1u) >> 1;
    unsigned ia = db_clamp_index((int)qp_av + self->off_a);
    unsigned ib = db_clamp_index((int)qp_av + self->off_b);
    db_thr_t t;
    t.alpha = DB_ALPHA[ia];
    t.beta  = DB_BETA[ib];
    t.tc0   = DB_TC0[ia];
    return t;
}

static db_thr_t db_thr_chroma_inner(const db_mb_t *m) {
    unsigned qpc = DB_QPC[db_clamp_index((int)m->qp_y + m->chroma_off)];
    unsigned ia = db_clamp_index((int)qpc + m->off_a);
    unsigned ib = db_clamp_index((int)qpc + m->off_b);
    db_thr_t t;
    t.alpha = DB_ALPHA[ia];
    t.beta  = DB_BETA[ib];
    t.tc0   = DB_TC0[ia];
    return t;
}

/* Correct chroma outer rule: map each side's luma QP with the (owning
 * MB's) chroma offset first, then round-average the mapped chroma QPs. */
static db_thr_t db_thr_chroma_outer(const db_mb_t *self, const db_mb_t *nb) {
    if (nb->qp_y == self->qp_y)
        return db_thr_chroma_inner(self);
    unsigned qs = DB_QPC[db_clamp_index((int)self->qp_y + self->chroma_off)];
    unsigned qn = DB_QPC[db_clamp_index((int)nb->qp_y   + self->chroma_off)];
    unsigned qp_av = (qs + qn + 1u) >> 1;
    unsigned ia = db_clamp_index((int)qp_av + self->off_a);
    unsigned ib = db_clamp_index((int)qp_av + self->off_b);
    db_thr_t t;
    t.alpha = DB_ALPHA[ia];
    t.beta  = DB_BETA[ib];
    t.tc0   = DB_TC0[ia];
    return t;
}

/* Boundary strength in natural coordinate space -------------------------- */

/* Reference identity is carried at the 8x8 partition/quadrant granularity
 * used by the H.264 reference lists (the production strength code indexes
 * refAddr[decoderBlockIndex >> 2], and decoder quads are the natural
 * 2x2 groups of 4x4 cells).  Canonical natural raster cell of quadrant q
 * (q = (cy/2)*2 + cx/2): q0 top-left r0, q1 top-right r2,
 * q2 bottom-left r8, q3 bottom-right r10. */
static int db_quad_ref_id(const db_mb_t *m, unsigned r) {
    static const unsigned qcanon[4] = { 0u, 2u, 8u, 10u };
    unsigned cx = r & 3u;
    unsigned cy = r >> 2;
    unsigned q = (cy >> 1) * 2u + (cx >> 1);
    return m->cell[qcanon[q]].ref_id;
}

/* Generic inter edge-segment rule (H.264 8.7.2.1): residual on either side
 * gives bS=2; otherwise differing reference identity or a motion-vector
 * component differing by >= 4 quarter-sample units gives bS=1; else 0.
 * MV/coeff are per 4x4 cell; ref identity is the quadrant value. */
static unsigned db_bs_inter_pair(int ca, int mv_ha, int mv_va, int ref_a,
                                 int cb, int mv_hb, int mv_vb, int ref_b) {
    if (ca || cb)
        return 2;
    if (ref_a != ref_b)
        return 1;
    if (db_absdiff(mv_ha, mv_hb) >= 4u ||
        db_absdiff(mv_va, mv_vb) >= 4u)
        return 1;
    return 0;
}

/* ---- low-level edge filters, coordinate form ----------------------------- */

/* Vertical luma edge at global column ex (q0 column; edge between ex-1 and
 * ex), four rows starting at y0.  bS in 1..4.  Updates in place. */
static void db_luma_ver_edge(uint8_t *p, unsigned stride, int ex, int y0,
                             unsigned bs, const db_thr_t *t) {
    unsigned alpha = t->alpha, beta = t->beta;
    int tc = (int)t->tc0[bs - 1u];

    for (int row = 0; row < 4; ++row) {
        int y = y0 + row;
        int p1 = p[(size_t)y * stride + (ex - 2)];
        int p0 = p[(size_t)y * stride + (ex - 1)];
        int q0 = p[(size_t)y * stride + (ex)];
        int q1 = p[(size_t)y * stride + (ex + 1)];

        if (db_absdiff(p0, q0) < alpha &&
            db_absdiff(p1, p0) < beta &&
            db_absdiff(q1, q0) < beta) {

            if (bs < 4) {
                int tmp = tc;
                int p2 = p[(size_t)y * stride + (ex - 3)];
                int q2 = p[(size_t)y * stride + (ex + 2)];

                if (db_absdiff(p2, p0) < beta) {
                    int val = (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1;
                    p[(size_t)y * stride + (ex - 2)] =
                        db_clip8(p1 + db_clampi(val, -tc, tc));
                    ++tmp;
                }
                if (db_absdiff(q2, q0) < beta) {
                    int val = (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1;
                    p[(size_t)y * stride + (ex + 1)] =
                        db_clip8(q1 + db_clampi(val, -tc, tc));
                    ++tmp;
                }

                int val = (((q0 - p0) << 2) + (p1 - q1) + 4) >> 3;
                int delta = db_clampi(val, -tmp, tmp);
                p[(size_t)y * stride + (ex - 1)] = db_clip8(p0 + delta);
                p[(size_t)y * stride + (ex)]     = db_clip8(q0 - delta);
            } else {
                int strong_flag =
                    (db_absdiff(p0, q0) < (alpha >> 2) + 2) ? 1 : 0;
                int p2 = p[(size_t)y * stride + (ex - 3)];
                int q2 = p[(size_t)y * stride + (ex + 2)];

                if (strong_flag && db_absdiff(p2, p0) < beta) {
                    int s = p1 + p0 + q0;
                    p[(size_t)y * stride + (ex - 1)] =
                        (uint8_t)((p2 + 2 * s + q1 + 4) >> 3);
                    p[(size_t)y * stride + (ex - 2)] =
                        (uint8_t)((p2 + s + 2) >> 2);
                    p[(size_t)y * stride + (ex - 3)] =
                        (uint8_t)((2 * p[(size_t)y * stride + (ex - 4)] +
                                   3 * p2 + s + 4) >> 3);
                } else {
                    p[(size_t)y * stride + (ex - 1)] =
                        (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
                }

                if (strong_flag && db_absdiff(q2, q0) < beta) {
                    int s = p0 + q0 + q1;
                    p[(size_t)y * stride + (ex)] =
                        (uint8_t)((p1 + 2 * s + q2 + 4) >> 3);
                    p[(size_t)y * stride + (ex + 1)] =
                        (uint8_t)((s + q2 + 2) >> 2);
                    p[(size_t)y * stride + (ex + 2)] =
                        (uint8_t)((2 * p[(size_t)y * stride + (ex + 3)] +
                                   3 * q2 + s + 4) >> 3);
                } else {
                    p[(size_t)y * stride + (ex)] =
                        (uint8_t)((2 * q1 + q0 + p1 + 2) >> 2);
                }
            }
        }
    }
}

/* Horizontal luma edge at global row ey (q0 row; edge between ey-1 and
 * ey), columns x0 .. x0+ncols-1 (ncols is 4 per 4x4 segment; the
 * production unified path is just four segments with identical bS). */
static void db_luma_hor_edge(uint8_t *p, unsigned stride, int x0, int ey,
                             unsigned ncols, unsigned bs, const db_thr_t *t) {
    unsigned alpha = t->alpha, beta = t->beta;
    int tc = (int)t->tc0[bs - 1u];

    for (int col = 0; col < (int)ncols; ++col) {
        int x = x0 + col;
        int p1 = p[(size_t)(ey - 2) * stride + x];
        int p0 = p[(size_t)(ey - 1) * stride + x];
        int q0 = p[(size_t)(ey)     * stride + x];
        int q1 = p[(size_t)(ey + 1) * stride + x];

        if (db_absdiff(p0, q0) < alpha &&
            db_absdiff(p1, p0) < beta &&
            db_absdiff(q1, q0) < beta) {

            if (bs < 4) {
                int tmp = tc;
                int p2 = p[(size_t)(ey - 3) * stride + x];

                if (db_absdiff(p2, p0) < beta) {
                    int val = (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1;
                    p[(size_t)(ey - 2) * stride + x] =
                        db_clip8(p1 + db_clampi(val, -tc, tc));
                    ++tmp;
                }

                int q2 = p[(size_t)(ey + 2) * stride + x];
                if (db_absdiff(q2, q0) < beta) {
                    int val = (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1;
                    p[(size_t)(ey + 1) * stride + x] =
                        db_clip8(q1 + db_clampi(val, -tc, tc));
                    ++tmp;
                }

                int val = (((q0 - p0) << 2) + (p1 - q1) + 4) >> 3;
                int delta = db_clampi(val, -tmp, tmp);
                p[(size_t)(ey - 1) * stride + x] = db_clip8(p0 + delta);
                p[(size_t)(ey)     * stride + x] = db_clip8(q0 - delta);
            } else {
                int strong_flag =
                    (db_absdiff(p0, q0) < (alpha >> 2) + 2) ? 1 : 0;
                int p2 = p[(size_t)(ey - 3) * stride + x];
                int q2 = p[(size_t)(ey + 2) * stride + x];

                if (strong_flag && db_absdiff(p2, p0) < beta) {
                    int s = p1 + p0 + q0;
                    p[(size_t)(ey - 1) * stride + x] =
                        (uint8_t)((p2 + 2 * s + q1 + 4) >> 3);
                    p[(size_t)(ey - 2) * stride + x] =
                        (uint8_t)((p2 + s + 2) >> 2);
                    p[(size_t)(ey - 3) * stride + x] =
                        (uint8_t)((2 * p[(size_t)(ey - 4) * stride + x] +
                                   3 * p2 + s + 4) >> 3);
                } else {
                    p[(size_t)(ey - 1) * stride + x] =
                        (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
                }

                if (strong_flag && db_absdiff(q2, q0) < beta) {
                    int s = p0 + q0 + q1;
                    p[(size_t)(ey)     * stride + x] =
                        (uint8_t)((p1 + 2 * s + q2 + 4) >> 3);
                    p[(size_t)(ey + 1) * stride + x] =
                        (uint8_t)((s + q2 + 2) >> 2);
                    p[(size_t)(ey + 2) * stride + x] =
                        (uint8_t)((2 * p[(size_t)(ey + 3) * stride + x] +
                                   3 * q2 + s + 4) >> 3);
                } else {
                    p[(size_t)(ey) * stride + x] =
                        (uint8_t)((2 * q1 + q0 + p1 + 2) >> 2);
                }
            }
        }
    }
}

/* Chroma vertical edge at chroma column ex, two chroma rows y0,y0+1. */
static void db_chroma_ver_edge(uint8_t *p, unsigned stride, int ex, int y0,
                               unsigned bs, const db_thr_t *t) {
    unsigned alpha = t->alpha, beta = t->beta;
    int tc_base = (int)t->tc0[bs - 1u] + 1;

    for (int row = 0; row < 2; ++row) {
        int y = y0 + row;
        int p1 = p[(size_t)y * stride + (ex - 2)];
        int p0 = p[(size_t)y * stride + (ex - 1)];
        int q0 = p[(size_t)y * stride + (ex)];
        int q1 = p[(size_t)y * stride + (ex + 1)];

        if (db_absdiff(p0, q0) < alpha &&
            db_absdiff(p1, p0) < beta &&
            db_absdiff(q1, q0) < beta) {
            if (bs < 4) {
                int val = (((q0 - p0) << 2) + (p1 - q1) + 4) >> 3;
                int delta = db_clampi(val, -tc_base, tc_base);
                p[(size_t)y * stride + (ex - 1)] = db_clip8(p0 + delta);
                p[(size_t)y * stride + (ex)]     = db_clip8(q0 - delta);
            } else {
                p[(size_t)y * stride + (ex - 1)] =
                    (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
                p[(size_t)y * stride + (ex)] =
                    (uint8_t)((2 * q1 + q0 + p1 + 2) >> 2);
            }
        }
    }
}

/* Chroma horizontal edge at chroma row ey, columns x0..x0+ncols-1. */
static void db_chroma_hor_edge(uint8_t *p, unsigned stride, int x0, int ey,
                               unsigned ncols, unsigned bs,
                               const db_thr_t *t) {
    unsigned alpha = t->alpha, beta = t->beta;
    int tc_base = (int)t->tc0[bs - 1u] + 1;

    for (int col = 0; col < (int)ncols; ++col) {
        int x = x0 + col;
        int p1 = p[(size_t)(ey - 2) * stride + x];
        int p0 = p[(size_t)(ey - 1) * stride + x];
        int q0 = p[(size_t)(ey)     * stride + x];
        int q1 = p[(size_t)(ey + 1) * stride + x];

        if (db_absdiff(p0, q0) < alpha &&
            db_absdiff(p1, p0) < beta &&
            db_absdiff(q1, q0) < beta) {
            if (bs < 4) {
                int val = (((q0 - p0) << 2) + (p1 - q1) + 4) >> 3;
                int delta = db_clampi(val, -tc_base, tc_base);
                p[(size_t)(ey - 1) * stride + x] = db_clip8(p0 + delta);
                p[(size_t)(ey)     * stride + x] = db_clip8(q0 - delta);
            } else {
                p[(size_t)(ey - 1) * stride + x] =
                    (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
                p[(size_t)(ey) * stride + x] =
                    (uint8_t)((2 * q1 + q0 + p1 + 2) >> 2);
            }
        }
    }
}

/* ---- grid attach / compare ---------------------------------------------- */

static void db_grid_attach(db_grid_t *g, unsigned mbw, unsigned mbh,
                           uint8_t *packed) {
    g->mbw = mbw;
    g->mbh = mbh;
    g->ystride = mbw * 16u;
    g->cstride = mbw * 8u;
    g->y = packed;
    g->cb = packed + (size_t)g->ystride * (mbh * 16u);
    g->cr = g->cb + (size_t)g->cstride * (mbh * 8u);
}

static size_t db_packed_size(unsigned mbw, unsigned mbh) {
    return (size_t)(mbw * 16u) * (mbh * 16u) +
           2u * (size_t)(mbw * 8u) * (mbh * 8u);
}

typedef struct {
    int found;          /* 1 if a difference was recorded */
    unsigned plane;     /* 0=Y, 1=Cb, 2=Cr */
    unsigned x, y;
    unsigned expected;  /* reference value */
    unsigned actual;    /* compared grid value */
} db_diff_t;

/* Compare two grids with identical geometry in deterministic plane /
 * row-major order.  Returns the total number of differing samples. */
static unsigned db_compare(const db_grid_t *ref, const db_grid_t *actual,
                           db_diff_t *first) {
    unsigned total = 0;
    if (first) { first->found = 0; }

    struct { const uint8_t *p; unsigned stride, w, h; unsigned plane; } planes[3] = {
        { ref->y,  ref->ystride, ref->mbw * 16u, ref->mbh * 16u, 0 },
        { ref->cb, ref->cstride, ref->mbw * 8u,  ref->mbh * 8u,  1 },
        { ref->cr, ref->cstride, ref->mbw * 8u,  ref->mbh * 8u,  2 }
    };
    const uint8_t *ap[3] = { actual->y, actual->cb, actual->cr };
    unsigned as[3] = { actual->ystride, actual->cstride, actual->cstride };

    for (unsigned pl = 0; pl < 3; ++pl) {
        for (unsigned y = 0; y < planes[pl].h; ++y) {
            for (unsigned x = 0; x < planes[pl].w; ++x) {
                unsigned rv = planes[pl].p[(size_t)y * planes[pl].stride + x];
                unsigned av = ap[pl][(size_t)y * as[pl] + x];
                if (rv != av) {
                    ++total;
                    if (first && !first->found) {
                        first->found = 1;
                        first->plane = planes[pl].plane;
                        first->x = x; first->y = y;
                        first->expected = rv; first->actual = av;
                    }
                }
            }
        }
    }
    return total;
}

/* ---- the independent whole-picture reference transform ------------------ */

/* Fill L[v][c] / T[v][c]: strength of the vertical edge at the left of
 * natural cell column c in 4-row band v and of the horizontal edge at the
 * top of cell (c,v).  Returns nonzero if any enabled edge is non-zero. */
static int db_compute_edges(const db_grid_t *g, unsigned mi,
                            unsigned L[4][4], unsigned T[4][4]) {
    const db_mb_t *m = &g->mb[mi];
    unsigned mbw = g->mbw;
    unsigned mx = mi % mbw;
    unsigned my = mi / mbw;
    int intra = (m->part == DB_INTRA);
    int have_left = (mx > 0 && m->idc != 1 &&
                     (m->idc != 2 || g->mb[mi - 1].slice_id == m->slice_id));
    int have_top  = (my > 0 && m->idc != 1 &&
                     (m->idc != 2 || g->mb[mi - mbw].slice_id == m->slice_id));
    int any = 0;

    for (unsigned v = 0; v < 4; ++v) {
        for (unsigned c = 0; c < 4; ++c) {
            L[v][c] = 0;
            T[v][c] = 0;

            /* Vertical edge at x = mx*16 + c*4 (left edge of cell (c,v)). */
            if (c == 0) {
                if (have_left) {
                    const db_mb_t *a = &g->mb[mi - 1];
                    unsigned ra = v * 4u + 0u;      /* self left column */
                    unsigned rb = v * 4u + 3u;      /* neighbour right column */
                    if (intra || a->part == DB_INTRA)
                        L[v][0] = 4;
                    else
                        L[v][0] = db_bs_inter_pair(
                            m->cell[ra].coeff, m->cell[ra].mv_h, m->cell[ra].mv_v,
                            db_quad_ref_id(m, ra),
                            a->cell[rb].coeff, a->cell[rb].mv_h, a->cell[rb].mv_v,
                            db_quad_ref_id(a, rb));
                }
            } else if (m->idc != 1) {
                unsigned ra = v * 4u + c;
                unsigned rb = v * 4u + c - 1u;
                if (intra)
                    L[v][c] = 3;
                else
                    L[v][c] = db_bs_inter_pair(
                        m->cell[ra].coeff, m->cell[ra].mv_h, m->cell[ra].mv_v,
                        db_quad_ref_id(m, ra),
                        m->cell[rb].coeff, m->cell[rb].mv_h, m->cell[rb].mv_v,
                        db_quad_ref_id(m, rb));
            }

            /* Horizontal edge at y = my*16 + v*4 (top edge of cell (c,v)). */
            if (v == 0) {
                if (have_top) {
                    const db_mb_t *b = &g->mb[mi - mbw];
                    unsigned ra = 0u * 4u + c;       /* owner top row */
                    unsigned rb = 3u * 4u + c;       /* above MB bottom row */
                    if (intra || b->part == DB_INTRA)
                        T[0][c] = 4;
                    else
                        T[0][c] = db_bs_inter_pair(
                            m->cell[ra].coeff, m->cell[ra].mv_h, m->cell[ra].mv_v,
                            db_quad_ref_id(m, ra),
                            b->cell[rb].coeff, b->cell[rb].mv_h, b->cell[rb].mv_v,
                            db_quad_ref_id(b, rb));
                }
            } else if (m->idc != 1) {
                unsigned ra = v * 4u + c;
                unsigned rb = (v - 1u) * 4u + c;
                if (intra)
                    T[v][c] = 3;
                else
                    T[v][c] = db_bs_inter_pair(
                        m->cell[ra].coeff, m->cell[ra].mv_h, m->cell[ra].mv_v,
                        db_quad_ref_id(m, ra),
                        m->cell[rb].coeff, m->cell[rb].mv_h, m->cell[rb].mv_v,
                        db_quad_ref_id(m, rb));
            }

            if (L[v][c] || T[v][c]) any = 1;
        }
    }
    (void)my;
    return any;
}

/* Run the complete independent reference deblock on g, mutating its
 * planes in place.  Order mirrors the required existing pipeline: MB
 * raster order; per MB luma first with four bands (all vertical edges
 * left-to-right, then the band horizontal edges); then chroma Cb/Cr with
 * the two chroma band pairs.  All updates are committed in place as the
 * walk goes; no original-image snapshot is used. */
static void db_deblock_grid(db_grid_t *g) {
    for (unsigned mi = 0; mi < (unsigned)g->mbw * g->mbh; ++mi) {
        db_mb_t *m = &g->mb[mi];
        unsigned mbw = g->mbw;
        unsigned mx = mi % mbw;
        unsigned my = mi / mbw;
        unsigned L[4][4], T[4][4];

        if (!db_compute_edges(g, mi, L, T))
            continue;

        int have_left = (mx > 0 && m->idc != 1 &&
                         (m->idc != 2 || g->mb[mi - 1].slice_id == m->slice_id));
        int have_top  = (my > 0 && m->idc != 1 &&
                         (m->idc != 2 || g->mb[mi - mbw].slice_id == m->slice_id));

        /* ---- luma ---- */
        db_thr_t th_in  = db_thr_luma_inner(m);
        db_thr_t th_lft = have_left ? db_thr_luma_outer(m, &g->mb[mi - 1]) : th_in;
        db_thr_t th_top = have_top  ? db_thr_luma_outer(m, &g->mb[mi - mbw]) : th_in;

        for (unsigned v = 0; v < 4; ++v) {
            int y0 = (int)(my * 16u + v * 4u);

            /* all vertical edges of this 4-row band first ... */
            for (unsigned k = 0; k < 4; ++k) {
                if (!L[v][k]) continue;
                int ex = (int)(mx * 16u + k * 4u);
                db_luma_ver_edge(g->y, g->ystride, ex, y0, L[v][k],
                                 k == 0 ? &th_lft : &th_in);
            }
            /* ... then the horizontal edge segments of the band */
            for (unsigned c = 0; c < 4; ++c) {
                if (!T[v][c]) continue;
                int x0 = (int)(mx * 16u + c * 4u);
                db_luma_hor_edge(g->y, g->ystride, x0, y0, 4, T[v][c],
                                 v == 0 ? &th_top : &th_in);
            }
        }

        /* ---- chroma (Cb and Cr; disjoint planes, same walk) ---- */
        db_thr_t tc_in  = db_thr_chroma_inner(m);
        db_thr_t tc_lft = have_left ? db_thr_chroma_outer(m, &g->mb[mi - 1]) : tc_in;
        db_thr_t tc_top = have_top  ? db_thr_chroma_outer(m, &g->mb[mi - mbw]) : tc_in;

        uint8_t *cp[2] = { g->cb, g->cr };
        for (unsigned pl = 0; pl < 2; ++pl) {
            uint8_t *p = cp[pl];
            for (unsigned vb = 0; vb < 2; ++vb) {
                int yb = (int)(my * 8u + vb * 4u);

                /* vertical chroma edges at chroma x=0 (MB left outer) and
                 * x=4 (luma x=8 mid edge); each call covers two chroma
                 * rows, matching the four luma bands paired up. */
                if (L[2 * vb][0])
                    db_chroma_ver_edge(p, g->cstride, (int)(mx * 8u), yb,
                                       L[2 * vb][0], &tc_lft);
                if (L[2 * vb + 1u][0])
                    db_chroma_ver_edge(p, g->cstride, (int)(mx * 8u), yb + 2,
                                       L[2 * vb + 1u][0], &tc_lft);
                if (L[2 * vb][2])
                    db_chroma_ver_edge(p, g->cstride, (int)(mx * 8u + 4u), yb,
                                       L[2 * vb][2], &tc_in);
                if (L[2 * vb + 1u][2])
                    db_chroma_ver_edge(p, g->cstride, (int)(mx * 8u + 4u), yb + 2,
                                       L[2 * vb + 1u][2], &tc_in);

                /* horizontal chroma edge at chroma row yb (luma y =
                 * my*16 + 8*vb), four 2-column segments. */
                for (unsigned c = 0; c < 4; ++c) {
                    if (!T[2 * vb][c]) continue;
                    int x0 = (int)(mx * 8u + c * 2u);
                    db_chroma_hor_edge(p, g->cstride, x0, yb, 2,
                                       T[2 * vb][c],
                                       vb == 0 ? &tc_top : &tc_in);
                }
            }
        }
    }
}

#endif /* TASK_DEBLOCK_REF_H */
