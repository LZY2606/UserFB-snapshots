/*
 * tests/deblock_contract.c — independent whole-picture numerical contract
 * for the portable C deblocking path of h264bsd.
 *
 * This file registers three groups of content cases (strength, threshold,
 * order) through task_support/check.h.  It defines task_cases and
 * task_case_count (the fixed task_support/driver.c runs them); it does NOT
 * define main.  The build line in task_support/run.sh compiles this file
 * together with every C source under src, the I_PCM fixture and driver.
 *
 * Every direct case drives the REAL public-internal entry point
 * h264bsdFilterPicture(image_t*, mbStorage_t*) on a real image_t plane
 * buffer and a real mbStorage_t raster grid (neighbour pointers wired with
 * the production h264bsdInitMbNeighbours).  The expected answer comes from
 * the independent natural-coordinate reference in tests/deblock_ref.h,
 * which enumerates edges by raster coordinates and lists the standard
 * alpha/beta/tC0/QpC tables itself; it never shares the production block
 * decoding-order permutation, threshold arrays or filter macros.  The
 * translation from natural 4x4 coordinates to the internal mbStorage_t
 * block numbering happens only in the adapter below.
 *
 * The last case builds a small Annex-B stream (reusing the I_PCM
 * construction style of task_support/fixture.c) with enabled deblocking,
 * mixed I_PCM / P_L0_16x16 macroblocks and two slice boundaries, runs it
 * through h264bsdDecode to h264bsdNextOutputPicture, and checks all three
 * planes against the same independent reference.
 */
#include "check.h"
#include "deblock_ref.h"

#include "h264bsd_deblocking.h"
#include "h264bsd_neighbour.h"
#include "h264bsd_decoder.h"
#include "h264bsd_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Small local helpers                                                 */
/* ------------------------------------------------------------------ */

static int check_u8_eq(unsigned got, unsigned want, const char *what) {
    if (got != want) {
        fprintf(stderr, "CONTRACT_SPOT %s got=%u want=%u\n", what, got, want);
        return 0;
    }
    return 1;
}

/* Deterministic tiny LCG for reproducible textures. */
typedef struct { uint32_t s; } rng_t;
static unsigned rng_u(rng_t *r) {
    uint32_t x = r->s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    r->s = x;
    return (unsigned)(x >> 8);
}

/* Distinct real reference storages behind refAddr.  Deblocking compares
 * the pointers, so tags map to these arrays; refPic numbers are set
 * identically by the adapter to prove the test uses identity, not ids. */
static uint8_t g_ref_store[16][768];

/* ------------------------------------------------------------------ */
/* Grid harness                                                        */
/* ------------------------------------------------------------------ */

#define CG_GUARD 64u

typedef struct {
    unsigned w, h;
    size_t ys, cs, img;
    ref_mb_t *d;          /* natural-coordinate scenario descriptors */
    mbStorage_t *m;       /* production grid */
    uint8_t *init;        /* canonical input image (Y|Cb|Cr layout) */
    uint8_t *ref;         /* independent reference working copy */
    uint8_t *prod;        /* production allocation: guard|image|guard */
} cg_t;

static cg_t *cg_new(unsigned w, unsigned h) {
    cg_t *c = (cg_t *)calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->w = w; c->h = h;
    c->ys = (size_t)w * 16 * h * 16;
    c->cs = (size_t)w * 8 * h * 8;
    c->img = c->ys + 2 * c->cs;
    c->d = (ref_mb_t *)calloc((size_t)w * h, sizeof(ref_mb_t));
    c->m = (mbStorage_t *)calloc((size_t)w * h, sizeof(mbStorage_t));
    c->init = (uint8_t *)malloc(c->img);
    c->ref = (uint8_t *)malloc(c->img);
    c->prod = (uint8_t *)malloc(c->img + 2 * CG_GUARD);
    if (!c->d || !c->m || !c->init || !c->ref || !c->prod) {
        free(c->d); free(c->m); free(c->init); free(c->ref); free(c->prod);
        free(c);
        return NULL;
    }
    memset(c->init, 128, c->img);
    return c;
}

static void cg_free(cg_t *c) {
    if (!c) return;
    free(c->d); free(c->m); free(c->init); free(c->ref); free(c->prod);
    free(c);
}

static unsigned cg_yl(const cg_t *c) { return c->w * 16; }
static unsigned cg_cl(const cg_t *c) { return c->w * 8; }

static void cg_set_y(cg_t *c, unsigned x, unsigned y, unsigned v) {
    c->init[(size_t)y * cg_yl(c) + x] = (uint8_t)v;
}
static void cg_set_cb(cg_t *c, unsigned x, unsigned y, unsigned v) {
    c->init[c->ys + (size_t)y * cg_cl(c) + x] = (uint8_t)v;
}
static void cg_set_cr(cg_t *c, unsigned x, unsigned y, unsigned v) {
    c->init[c->ys + c->cs + (size_t)y * cg_cl(c) + x] = (uint8_t)v;
}

static unsigned cg_prod_y(const cg_t *c, unsigned x, unsigned y) {
    return c->prod[CG_GUARD + (size_t)y * cg_yl(c) + x];
}
static unsigned cg_init_y(const cg_t *c, unsigned x, unsigned y) {
    return c->init[(size_t)y * cg_yl(c) + x];
}
static unsigned cg_prod_cb(const cg_t *c, unsigned x, unsigned y) {
    return c->prod[CG_GUARD + c->ys + (size_t)y * cg_cl(c) + x];
}
static unsigned cg_init_cb(const cg_t *c, unsigned x, unsigned y) {
    return c->init[c->ys + (size_t)y * cg_cl(c) + x];
}
static unsigned cg_prod_cr(const cg_t *c, unsigned x, unsigned y) {
    return c->prod[CG_GUARD + c->ys + c->cs + (size_t)y * cg_cl(c) + x];
}

static unsigned cg_y_changed(cg_t *c, unsigned x0, unsigned y0,
                             unsigned x1, unsigned y1) {
    unsigned n = 0, x, y;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            if (cg_prod_y(c, x, y) != cg_init_y(c, x, y)) n++;
    return n;
}

/* Natural raster 4x4 position k = r*4+c -> h264bsd internal decoded
 * block index.  This permutation is the H.264 macroblock block-decoding
 * order; it lives ONLY in the input adapter.  deblock_ref.h deliberately
 * has no such table and walks natural (r,c) coordinates. */
static const unsigned NAT_TO_INTERNAL[16] =
    {0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};

static void cg_adapt(cg_t *c) {
    unsigned n = c->w * c->h, mi, r, cc, q;
    for (mi = 0; mi < n; mi++) {
        const ref_mb_t *dm = &c->d[mi];
        mbStorage_t *pm = &c->m[mi];
        memset(pm, 0, sizeof(*pm));
        pm->mbType = dm->intra ? I_PCM : (mbType_e)dm->part;
        pm->sliceId = dm->slice_id;
        pm->disableDeblockingFilterIdc = (u32)dm->idc;
        pm->filterOffsetA = dm->off_a;
        pm->filterOffsetB = dm->off_b;
        pm->qpY = (u32)dm->qp_y;
        pm->chromaQpIndexOffset = dm->chroma_off;
        for (r = 0; r < 4; r++) {
            for (cc = 0; cc < 4; cc++) {
                unsigned k = r * 4 + cc;
                unsigned ii = NAT_TO_INTERNAL[k];
                const ref_nb_t *nb = &dm->nb[r][cc];
                pm->mv[ii].hor = (i16)nb->mv_h;
                pm->mv[ii].ver = (i16)nb->mv_v;
                pm->totalCoeff[ii] = (i16)(nb->coeff ? 1 : 0);
            }
        }
        for (q = 0; q < 4; q++) {
            unsigned qr = (q >= 2) ? 2u : 0u;
            unsigned qc = (q & 1u) ? 2u : 0u;
            int tag = dm->nb[qr][qc].ref_tag;
            pm->refAddr[q] = g_ref_store[(unsigned)tag & 15u];
            /* Same refPic number on purpose: identity is the pointer. */
            pm->refPic[q] = 7;
        }
    }
    h264bsdInitMbNeighbours(c->m, c->w, n);
}

/* Run the independent reference on c->ref and production on c->prod,
 * then byte-compare all three planes and the outer canaries.
 * Returns 1 on exact match (and intact sentinels), 0 with a first-diff
 * report otherwise. */
static int cg_run_compare(cg_t *c, const char *tag) {
    size_t i;
    memcpy(c->ref, c->init, c->img);
    {
        ref_grid_t g;
        memset(&g, 0, sizeof(g));
        g.wmb = c->w; g.hmb = c->h;
        g.y = c->ref;
        g.cb = c->ref + c->ys;
        g.cr = c->ref + c->ys + c->cs;
        g.mb = c->d;
        deblock_ref_run(&g);
    }

    memset(c->prod, 0xAA, CG_GUARD);
    memcpy(c->prod + CG_GUARD, c->init, c->img);
    memset(c->prod + CG_GUARD + c->img, 0x55, CG_GUARD);
    cg_adapt(c);
    {
        image_t im;
        memset(&im, 0, sizeof(im));
        im.data = c->prod + CG_GUARD;
        im.width = c->w;
        im.height = c->h;
        h264bsdFilterPicture(&im, c->m);
    }

    for (i = 0; i < c->img; i++) {
        if (c->prod[CG_GUARD + i] != c->ref[i]) {
            const char *pn;
            unsigned stride, off, x, y;
            if (i < c->ys) {
                pn = "Y"; stride = cg_yl(c); off = (unsigned)i;
            } else if (i < c->ys + c->cs) {
                pn = "Cb"; stride = cg_cl(c); off = (unsigned)(i - c->ys);
            } else {
                pn = "Cr"; stride = cg_cl(c);
                off = (unsigned)(i - c->ys - c->cs);
            }
            x = off % stride; y = off / stride;
            fprintf(stderr, "CONTRACT_DIFF %s plane=%s x=%u y=%u ref=%u prod=%u "
                    "byte=%zu\n", tag, pn, x, y, c->ref[i],
                    c->prod[CG_GUARD + i], i);
            return 0;
        }
    }
    for (i = 0; i < CG_GUARD; i++) {
        if (c->prod[i] != 0xAA ||
            c->prod[CG_GUARD + c->img + i] != 0x55) {
            fprintf(stderr, "CONTRACT_GUARD %s corrupt sentinel index=%zu\n",
                    tag, i);
            return 0;
        }
    }
    return 1;
}

static void cg_bs(cg_t *c, unsigned mi, unsigned bs[4][4][2],
                  int *fi, int *ft, int *fl) {
    ref_grid_t g;
    memset(&g, 0, sizeof(g));
    g.wmb = c->w; g.hmb = c->h; g.mb = c->d;
    ref_boundary_strengths(&g, mi, bs, fi, ft, fl);
}

/* Benign uniform inter 16x16 descriptor. */
static void mb_inter(ref_mb_t *m, unsigned qp, int co, int oa, int ob,
                     unsigned slice, int idc, int tag) {
    unsigned r, cc;
    memset(m, 0, sizeof(*m));
    m->intra = 0;
    m->part = (int)P_L0_16x16;
    m->slice_id = (int)slice;
    m->idc = idc;
    m->off_a = oa; m->off_b = ob;
    m->qp_y = qp;
    m->chroma_off = co;
    for (r = 0; r < 4; r++)
        for (cc = 0; cc < 4; cc++)
            m->nb[r][cc].ref_tag = tag;
}

static void mb_intra(ref_mb_t *m, unsigned qp, int co, int oa, int ob,
                     unsigned slice, int idc) {
    unsigned r, cc;
    memset(m, 0, sizeof(*m));
    m->intra = 1;
    m->part = (int)I_PCM;
    m->slice_id = (int)slice;
    m->idc = idc;
    m->off_a = oa; m->off_b = ob;
    m->qp_y = qp;
    m->chroma_off = co;
    for (r = 0; r < 4; r++)
        for (cc = 0; cc < 4; cc++) {
            m->nb[r][cc].coeff = 1;
            m->nb[r][cc].ref_tag = 0;
        }
}

/* Gentle ramp across a vertical edge at q0 column ex, segment row y0..y0+3.
 * Values keep neighbour gradients below the qp=34 beta=10 gate. */
static void paint_v_ramp(cg_t *c, unsigned ex, unsigned y0) {
    int dy, dc;
    for (dy = 0; dy < 4; dy++)
        for (dc = -3; dc <= 3; dc++) {
            int v = 128 + dc * 6 + dy * 2;
            if (v < 0) v = 0; if (v > 255) v = 255;
            cg_set_y(c, (unsigned)((int)ex + dc), y0 + (unsigned)dy,
                     (unsigned)v);
        }
}

/* ------------------------------------------------------------------ */
/* strength group                                                      */
/* ------------------------------------------------------------------ */

/* All-intra 3x2 grid: intra outer edges get bS=4, inner edges bS=3; the
 * dense textured grid is the first broad whole-picture contract. */
static int case_strength_intra_grid(void) {
    cg_t *c = cg_new(3, 2);
    rng_t r = { 0x9e3779b9u };
    unsigned mi, x, y;
    unsigned bs[4][4][2]; int fi, ft, fl;
    if (!c) return 1;

    for (mi = 0; mi < 6; mi++)
        mb_intra(&c->d[mi], 38, 0, 0, 0, mi / 3, 0);

    /* Block-grid texture: a per-4x4-block base with a mild intra-block
     * ramp.  Boundary contrasts drive the intra strengths while the
     * near-edge neighbour gradients stay inside the beta gates. */
    for (y = 0; y < 32; y++)
        for (x = 0; x < 48; x++) {
            unsigned bx = x / 4, by = y / 4;
            unsigned base = 96 + ((bx * 11u + by * 7u +
                                   (unsigned)rng_u(&r) % 20u) % 70u);
            unsigned v = base + (x % 4) * 2u + (y % 4) * 2u;
            cg_set_y(c, x, y, v > 255 ? 255 : v);
        }
    for (y = 0; y < 16; y++)
        for (x = 0; x < 24; x++) {
            unsigned bx = x / 2, by = y / 2;
            unsigned base = 104 + ((bx * 7u + by * 11u) % 56u);
            cg_set_cb(c, x, y, base + (x % 2) * 2 + (y % 2) * 2);
            cg_set_cr(c, x, y, (unsigned)(255 - base));
        }

    cg_bs(c, 1, bs, &fi, &ft, &fl); /* top-middle MB: left outer exists */
    TASK_CHECK(fi && fl && !ft);
    TASK_CHECK(bs[0][0][REF_EDGE_LEFT] == 4);
    TASK_CHECK(bs[3][0][REF_EDGE_LEFT] == 4);   /* outer left column */
    TASK_CHECK(bs[2][3][REF_EDGE_LEFT] == 3);   /* inner left edge */
    TASK_CHECK(bs[1][2][REF_EDGE_TOP] == 3);
    cg_bs(c, 3, bs, &fi, &ft, &fl); /* bottom-left MB: top outer exists */
    TASK_CHECK(fi && ft && !fl);
    TASK_CHECK(bs[0][2][REF_EDGE_TOP] == 4);
    TASK_CHECK(bs[3][3][REF_EDGE_TOP] == 3);

    TASK_CHECK(cg_run_compare(c, "strength_intra_grid"));
    TASK_CHECK(cg_y_changed(c, 0, 0, 47, 31) > 500);
    cg_free(c);
    return 0;
}

/* Cross-MB outer edge rules on a 5x1 strip.  All five MBs are P_8x8 so
 * per-quadrant motion/ref data is legitimate and the production outer-edge
 * strength reads the same natural segment pairs as the reference.  The
 * four inter-MB edges exercise, in raster order:
 *   E01 x=16: MV component diff exactly 3 (below the >=4 threshold) and
 *             equal reference identity -> bS=0, content preserved;
 *   E12 x=32: residual on the neighbour's edge blocks -> bS=2;
 *   E23 x=48: distinct real ref storages (same refPic number) -> bS=1;
 *   E34 x=64: same storage but quadrant MV component diff exactly 4 -> bS=1.
 */
static int case_strength_outer_rules(void) {
    cg_t *c = cg_new(5, 1);
    unsigned bs[4][4][2]; int fi, ft, fl;
    unsigned r, cc;
    if (!c) return 1;

    /* MB0 (x0), P_8x8, tag0.  Its top-right quadrant (right column,
     * rows 0-1) carries mv_h=3 so E01 segments r0/r1 stay below threshold;
     * all other quadrants are uniform zero. */
    mb_inter(&c->d[0], 34, 0, 0, 0, 0, 0, 0);
    c->d[0].part = (int)P_8x8;
    for (r = 0; r < 2; r++)
        for (cc = 2; cc < 4; cc++)
            c->d[0].nb[r][cc].mv_h = 3;

    /* MB1 (x16), P_8x8, tag0 (same storage as MB0).  Its right-column
     * blocks carry residual coeffs that light E12 (the edge at x=32 is
     * processed by MB2 and reads MB1's right column). */
    mb_inter(&c->d[1], 34, 0, 0, 0, 0, 0, 0);
    c->d[1].part = (int)P_8x8;
    for (r = 0; r < 4; r++)
        c->d[1].nb[r][3].coeff = 1;

    /* MB2 (x32), P_8x8, tag1 (distinct storage). */
    mb_inter(&c->d[2], 34, 0, 0, 0, 0, 0, 1);
    c->d[2].part = (int)P_8x8;

    /* MB3 (x48), P_8x8, tag2 (distinct from MB2's tag1 -> E23 identity). */
    mb_inter(&c->d[3], 34, 0, 0, 0, 0, 0, 2);
    c->d[3].part = (int)P_8x8;

    /* MB4 (x64), P_8x8, tag2 (same storage as MB3 -> E34 ref equal);
     * left quadrants carry MV diff exactly 4 against MB3's zero MVs. */
    mb_inter(&c->d[4], 34, 0, 0, 0, 0, 0, 2);
    c->d[4].part = (int)P_8x8;
    for (r = 0; r < 2; r++)
        for (cc = 0; cc < 2; cc++)
            c->d[4].nb[r][cc].mv_h = 4;   /* E34 r0/r1 horizontal */
    for (r = 2; r < 4; r++)
        for (cc = 0; cc < 2; cc++)
            c->d[4].nb[r][cc].mv_v = 4;   /* E34 r2/r3 vertical */

    /* Gentle ramps on every outer-edge segment so active strengths move
     * recognizable pixels and the bS0 edge has content to preserve. */
    for (r = 0; r < 4; r++) {
        paint_v_ramp(c, 16, r * 4);  /* E01 control (bS0) */
        paint_v_ramp(c, 32, r * 4);  /* E12 residual (bS2) */
        paint_v_ramp(c, 48, r * 4);  /* E23 ref identity (bS1) */
        paint_v_ramp(c, 64, r * 4);  /* E34 MV threshold (bS1) */
    }

    cg_bs(c, 1, bs, &fi, &ft, &fl); /* E01 = MB1 left */
    TASK_CHECK(fl);
    TASK_CHECK(bs[0][0][REF_EDGE_LEFT] == 0);
    TASK_CHECK(bs[1][0][REF_EDGE_LEFT] == 0);
    TASK_CHECK(bs[2][0][REF_EDGE_LEFT] == 0);
    TASK_CHECK(bs[3][0][REF_EDGE_LEFT] == 0);
    cg_bs(c, 2, bs, &fi, &ft, &fl); /* E12 = MB2 left, residual */
    TASK_CHECK(bs[0][0][REF_EDGE_LEFT] == 2 &&
               bs[1][0][REF_EDGE_LEFT] == 2 &&
               bs[2][0][REF_EDGE_LEFT] == 2 &&
               bs[3][0][REF_EDGE_LEFT] == 2);
    cg_bs(c, 3, bs, &fi, &ft, &fl); /* E23 = MB3 left, ref identity */
    TASK_CHECK(bs[0][0][REF_EDGE_LEFT] == 1 &&
               bs[1][0][REF_EDGE_LEFT] == 1 &&
               bs[2][0][REF_EDGE_LEFT] == 1 &&
               bs[3][0][REF_EDGE_LEFT] == 1);
    cg_bs(c, 4, bs, &fi, &ft, &fl); /* E34 = MB4 left, MV=4 */
    TASK_CHECK(bs[0][0][REF_EDGE_LEFT] == 1 &&
               bs[1][0][REF_EDGE_LEFT] == 1 &&
               bs[2][0][REF_EDGE_LEFT] == 1 &&
               bs[3][0][REF_EDGE_LEFT] == 1);

    TASK_CHECK(cg_run_compare(c, "strength_outer_rules"));

    /* E01 is below the MV threshold on every segment: its ramp survives
     * unchanged (this is the explicit "no filtering" content check). */
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 16, 0), cg_init_y(c, 16, 0),
                            "E01 bS0 edge top"));
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 15, 7), cg_init_y(c, 15, 7),
                            "E01 bS0 context"));
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 16, 15), cg_init_y(c, 16, 15),
                            "E01 bS0 edge bottom"));
    /* The selected active strengths must move recognizable pixels somewhere
     * in their edge bands (band counts are robust to in-place chaining from
     * neighbouring edges; the whole-plane compare above is the exact check). */
    TASK_CHECK(cg_y_changed(c, 30, 0, 34, 15) >= 4);  /* E12 residual */
    TASK_CHECK(cg_y_changed(c, 46, 0, 50, 3) >= 1);   /* E23 identity r0 */
    TASK_CHECK(cg_y_changed(c, 62, 0, 66, 15) >= 4);  /* E34 MV=4 */
    cg_free(c);
    return 0;
}

/* One MB per partition mode (16x16, 16x8, 8x16, 8x8) in a row; the
 * partition-specific strength shortcut branches must all agree with the
 * natural-coordinate reference after the adapter's block renumbering. */
static int case_strength_partitions(void) {
    cg_t *c = cg_new(4, 1);
    unsigned bs[4][4][2]; int fi, ft, fl;
    unsigned x, y;
    if (!c) return 1;

    /* MB0: P_L0_16x16, a residual block lights an inner left edge. */
    mb_inter(&c->d[0], 30, 0, 0, 0, 0, 0, 0);
    c->d[0].part = (int)P_L0_16x16;
    c->d[0].nb[0][0].coeff = 1;

    /* MB1: P_L0_L0_16x8; top/bottom partitions differ in ref + MV. */
    mb_inter(&c->d[1], 30, 0, 0, 0, 0, 0, 0);
    c->d[1].part = (int)P_L0_L0_16x8;
    {
        unsigned r, cc;
        for (r = 2; r < 4; r++)
            for (cc = 0; cc < 4; cc++) {
                c->d[1].nb[r][cc].ref_tag = 1;
                c->d[1].nb[r][cc].mv_h = 4;
            }
    }
    c->d[1].nb[2][0].coeff = 1;

    /* MB2: P_L0_L0_8x16; left/right partitions differ vertically. */
    mb_inter(&c->d[2], 30, 0, 0, 0, 0, 0, 0);
    c->d[2].part = (int)P_L0_L0_8x16;
    {
        unsigned r, cc;
        for (r = 0; r < 4; r++)
            for (cc = 2; cc < 4; cc++) {
                c->d[2].nb[r][cc].ref_tag = 1;
                c->d[2].nb[r][cc].mv_v = 4;
            }
    }
    c->d[2].nb[0][2].coeff = 1;

    /* MB3: P_8x8; four 8x8 sub-blocks with distinct identity/MV. */
    mb_inter(&c->d[3], 30, 0, 0, 0, 0, 0, 0);
    c->d[3].part = (int)P_8x8;
    {
        static const int qmh[4] = {0, 4, 0, 2};
        static const int qmv[4] = {0, 0, 4, 2};
        unsigned q, r, cc;
        for (q = 0; q < 4; q++) {
            unsigned r0 = (q >= 2) ? 2 : 0, c0 = (q & 1) ? 2 : 0;
            for (r = r0; r < r0 + 2; r++)
                for (cc = c0; cc < c0 + 2; cc++) {
                    c->d[3].nb[r][cc].ref_tag = 2 + (int)q;
                    c->d[3].nb[r][cc].mv_h = qmh[q];
                    c->d[3].nb[r][cc].mv_v = qmv[q];
                }
        }
    }
    c->d[3].nb[2][2].coeff = 1;
    c->d[3].nb[0][0].coeff = 1;

    /* Smooth gradient texture so active edges move pixels. */
    for (y = 0; y < 16; y++)
        for (x = 0; x < 64; x++)
            cg_set_y(c, x, y, (unsigned)(100 + (x * 4 + y * 3) % 140));

    cg_bs(c, 1, bs, &fi, &ft, &fl);
    TASK_CHECK(bs[2][0][REF_EDGE_TOP] == 2); /* residual on middle edge */
    TASK_CHECK(bs[2][1][REF_EDGE_TOP] == 1); /* partition MV/ref diff */
    TASK_CHECK(bs[2][3][REF_EDGE_TOP] == 1);
    cg_bs(c, 2, bs, &fi, &ft, &fl);
    TASK_CHECK(bs[0][2][REF_EDGE_LEFT] == 2);
    TASK_CHECK(bs[1][2][REF_EDGE_LEFT] == 1);
    TASK_CHECK(bs[3][2][REF_EDGE_LEFT] == 1);
    cg_bs(c, 3, bs, &fi, &ft, &fl);
    TASK_CHECK(bs[0][1][REF_EDGE_LEFT] == 2); /* coeff inside 8x8 quadrant */

    TASK_CHECK(cg_run_compare(c, "strength_partitions"));
    TASK_CHECK(cg_y_changed(c, 0, 0, 63, 15) > 40);
    cg_free(c);
    return 0;
}

/* sliceId x disableDeblockingFilterIdc gating on a 3x3 grid of row slices:
 * idc=2 blocks cross-slice outer edges but keeps inner edges; idc=1 skips
 * the whole MB; idc=0 filters across slices.  Disabled-edge neighbour
 * pixels and the centre of the idc=1 MB must be preserved. */
static int case_strength_slice_gating(void) {
    cg_t *c = cg_new(3, 3);
    unsigned mi;
    unsigned bs[4][4][2]; int fi, ft, fl;
    unsigned x, y;
    if (!c) return 1;

    for (mi = 0; mi < 9; mi++) {
        unsigned row = mi / 3;
        if (row == 0) {
            /* Clean inter MBs with zero strength -> they do not write the
             * boundary rows used by the preservation probes. */
            mb_inter(&c->d[mi], 30, 0, 0, 0, 0, 0, 0);
        } else if (row == 1) {
            int idc = (mi == 4) ? 1 : 2;
            mb_intra(&c->d[mi], 30, 0, 0, 0, 1, idc);
        } else {
            mb_intra(&c->d[mi], 30, 0, 0, 0, 2, 0);
        }
    }

    for (y = 0; y < 48; y++)
        for (x = 0; x < 48; x++)
            cg_set_y(c, x, y, (unsigned)(128 + (x * 3 + y * 5) % 60 - 30));
    for (y = 0; y < 24; y++)
        for (x = 0; x < 24; x++) {
            cg_set_cb(c, x, y, (unsigned)(128 + (x * 2 + y * 3) % 40 - 20));
            cg_set_cr(c, x, y, (unsigned)(128 + (x * 2 + y * 3) % 40 - 20));
        }

    cg_bs(c, 3, bs, &fi, &ft, &fl); /* MB(1,0): idc2, cross slice top */
    TASK_CHECK(fi && !ft && !fl);   /* col0 has no left neighbour */
    TASK_CHECK(bs[0][0][REF_EDGE_TOP] == 0);
    cg_bs(c, 4, bs, &fi, &ft, &fl); /* MB(1,1): idc1 -> nothing */
    TASK_CHECK(!fi);
    cg_bs(c, 6, bs, &fi, &ft, &fl); /* MB(2,0): idc0 cross slice top */
    TASK_CHECK(fi && ft);
    TASK_CHECK(bs[0][0][REF_EDGE_TOP] == 4);

    TASK_CHECK(cg_run_compare(c, "strength_slice_gating"));

    /* Disabled cross-slice horizontal edge (y=16) at the clean left
     * column of MB(1,0): both p and q rows stay as input. */
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 0, 15), cg_init_y(c, 0, 15),
                            "gate y15 x0 preserved"));
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 0, 16), cg_init_y(c, 0, 16),
                            "gate y16 x0 preserved"));
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 1, 16), cg_init_y(c, 1, 16),
                            "gate y16 x1 preserved"));
    TASK_CHECK(check_u8_eq(cg_prod_cb(c, 0, 7), cg_init_cb(c, 0, 7),
                            "gate chroma y7 preserved"));
    TASK_CHECK(check_u8_eq(cg_prod_cb(c, 0, 8), cg_init_cb(c, 0, 8),
                            "gate chroma y8 preserved"));
    /* The idc=1 centre MB is never filtered by itself. */
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 24, 24), cg_init_y(c, 24, 24),
                            "idc1 centre preserved"));
    /* The idc=0 cross-slice edge between row1 and row2 is active. */
    TASK_CHECK(cg_y_changed(c, 0, 30, 15, 33) > 0);
    cg_free(c);
    return 0;
}

/* ------------------------------------------------------------------ */
/* threshold group                                                     */
/* ------------------------------------------------------------------ */

/* Hand-computed luma normal filter with tc expansion via the two
 * neighbour updates: qp=36, offA=0 (alpha index 36 -> 50), offB=+6
 * (beta index 42 -> 14); bS=2 -> tc0[36][1]=3.  The placed row-0
 * profile makes both p2/q2 conditions pass, raising the clip window to
 * +/-5 and clipping the raw delta 18 to 5.  Exact output constants are
 * checked against the production buffer. */
static int case_threshold_luma_tc(void) {
    cg_t *c = cg_new(2, 2);
    ref_thr_t th[3];
    if (!c) return 1;

    mb_inter(&c->d[0], 36, 0, 0, 6, 0, 0, 0); /* featured MB */
    c->d[0].nb[0][2].coeff = 1;               /* bS=2 on x=8 row group */
    mb_inter(&c->d[1], 36, 0, 0, 0, 0, 0, 0);
    mb_inter(&c->d[2], 36, 0, 0, 0, 0, 0, 0);
    mb_inter(&c->d[3], 36, 0, 0, 0, 0, 0, 0);

    /* Edge x=8, row y=0 context: p2..q2 at columns 5..10. */
    cg_set_y(c, 5, 0, 108);
    cg_set_y(c, 6, 0, 104);
    cg_set_y(c, 7, 0, 100);
    cg_set_y(c, 8, 0, 145);
    cg_set_y(c, 9, 0, 141);
    cg_set_y(c, 10, 0, 137);

    ref_luma_thresholds(&c->d[0], NULL, NULL, 0, 0, th);
    TASK_CHECK(th[REF_EDGE_INNER].alpha == 50);
    TASK_CHECK(th[REF_EDGE_INNER].beta == 14);
    TASK_CHECK(th[REF_EDGE_INNER].tc[1] == 3);

    TASK_CHECK(cg_run_compare(c, "threshold_luma_tc"));

    TASK_CHECK(check_u8_eq(cg_prod_y(c, 6, 0), 107, "tc p1 update"));
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 7, 0), 105, "tc p0 clipped"));
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 8, 0), 140, "tc q0 clipped"));
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 9, 0), 138, "tc q1 update"));
    cg_free(c);
    return 0;
}

/* Chroma outer-edge QP mapping order.  E1 (MB1 left, positive
 * chromaQpIndexOffset +3, independent offA=+8/offB=0) has current luma
 * QP 49 vs neighbour 24; the reference maps both sides through QpC
 * separately then rounds the average (correct indexA 41, chroma tc 6).
 * A degeneration that averages luma QPs before the QpC map yields indexA
 * 44 / tc 9 and a different edge pixel.  E2 covers a negative offset -3
 * on a top edge with its own threshold constants. */
static int case_threshold_chroma_map(void) {
    cg_t *c = cg_new(3, 2);
    ref_thr_t thL[3], thT[3];
    unsigned y;
    if (!c) return 1;

    /* MB0 (0,0): E1 left neighbour with qp24; also E2 top neighbour
     * with qp49? No -- E2's above neighbour is MB1 (qp49).  MB0 feeds E1
     * only; its bottom row coeffs also light the E2 outer edge via MB3
     * below-left... E2 is MB(1,1)=mi4 top against MB1. */
    mb_inter(&c->d[0], 24, 3, 0, 0, 0, 0, 0);
    for (y = 0; y < 4; y++) c->d[0].nb[y][3].coeff = 1; /* E1 segments */
    for (unsigned cc = 0; cc < 4; cc++) c->d[0].nb[3][cc].coeff = 1;

    /* MB1 (1,0): E1 processing MB, qp49, coff +3, offA +8 / offB 0. */
    mb_inter(&c->d[1], 49, 3, 8, 0, 0, 0, 1);
    for (y = 0; y < 4; y++) c->d[1].nb[y][0].coeff = 1;

    mb_inter(&c->d[2], 30, 0, 0, 0, 0, 0, 0);
    mb_inter(&c->d[3], 30, 0, 0, 0, 0, 0, 0); /* MB(0,1) benign */

    /* MB4 (1,1): E2 processing MB (top edge against MB1 qp49),
     * coff -3, offA +8 / offB 0; its top segments are forced bS2 by
     * MB1's bottom-row coeffs and its own top-row coeffs. */
    mb_inter(&c->d[4], 24, -3, 8, 0, 1, 0, 2);
    for (unsigned cc = 0; cc < 4; cc++) c->d[4].nb[0][cc].coeff = 1;
    /* MB5 (2,1) benign. */
    mb_inter(&c->d[5], 30, 0, 0, 0, 1, 0, 0);

    /* Y stays flat: luma filtering is numerically a no-op there; the
     * case isolates chroma threshold ordering. */
    /* E1 chroma vertical edge at Cb/Cr x=8 (q0 column), rows 0..7:
     * p1=x6=104 p0=x7=100 q0=x8=130 q1=x9=126 -> raw val 12. */
    for (y = 0; y < 8; y++) {
        cg_set_cb(c, 6, y, 104); cg_set_cb(c, 7, y, 100);
        cg_set_cb(c, 8, y, 130); cg_set_cb(c, 9, y, 126);
        cg_set_cr(c, 6, y, 104); cg_set_cr(c, 7, y, 100);
        cg_set_cr(c, 8, y, 130); cg_set_cr(c, 9, y, 126);
    }
    /* E2 chroma horizontal edge at y=8 over MB4 columns x=0..7: a gentle
     * ramp so the edge is exercised (exact spots are order-coupled with
     * E1's continuation, so only the whole-plane compare anchors it). */
    for (unsigned x = 0; x < 8; x++) {
        cg_set_cb(c, x, 8, (unsigned)(96 + x * 6));
        cg_set_cr(c, x, 8, (unsigned)(96 + x * 6));
    }

    ref_chroma_thresholds(&c->d[1], NULL, &c->d[0], 0, 1, thL);
    TASK_CHECK(thL[REF_EDGE_LEFT].alpha == 90);
    TASK_CHECK(thL[REF_EDGE_LEFT].beta == 9);
    TASK_CHECK(thL[REF_EDGE_LEFT].tc[1] == 5); /* tc0[41][1], chroma +1 */
    ref_chroma_thresholds(&c->d[4], &c->d[1], NULL, 1, 0, thT);
    TASK_CHECK(thT[REF_EDGE_TOP].alpha == 63);
    TASK_CHECK(thT[REF_EDGE_TOP].beta == 8);
    TASK_CHECK(thT[REF_EDGE_TOP].tc[1] == 4); /* tc0[38][1] */

    TASK_CHECK(cg_run_compare(c, "threshold_chroma_map"));

    /* Correct per-side mapping gives delta clipped to +/-6: the row-0
     * E1 edge pixels land at 106 / 124 in both chroma planes.  The
     * luma-average-first degeneration would produce 109 / 121 here. */
    TASK_CHECK(check_u8_eq(cg_prod_cb(c, 7, 0), 106, "chroma E1 p0 map"));
    TASK_CHECK(check_u8_eq(cg_prod_cb(c, 8, 0), 124, "chroma E1 q0 map"));
    TASK_CHECK(check_u8_eq(cg_prod_cr(c, 7, 0), 106, "chroma Cr E1 p0 map"));
    TASK_CHECK(check_u8_eq(cg_prod_cr(c, 8, 0), 124, "chroma Cr E1 q0 map"));
    cg_free(c);
    return 0;
}

/* Gate rejection vs passing plus the bS=4 strong filter's two per-side
 * conditions and three-neighbour updates, with hand-computed constants. */
static int case_threshold_gate_strong(void) {
    cg_t *c = cg_new(2, 1);
    ref_thr_t th[3];
    if (!c) return 1;

    mb_intra(&c->d[0], 30, 0, 0, 0, 0, 0);
    mb_intra(&c->d[1], 30, 0, 0, 0, 0, 0);

    /* Alpha/beta rejection on MB0 inner vertical edge x=8 row y=0:
     * p0=10 vs q0=240 far exceeds alpha=25 -> the edge is untouched. */
    cg_set_y(c, 7, 0, 10);
    cg_set_y(c, 8, 0, 240);

    /* Strong outer edge MB0|MB1 at x=16, row y=0 context columns
     * p3..q3 = col12..19.  col11=200 makes MB0's x=12 inner edge fail
     * its gate so it cannot rewrite the strong profile inputs. */
    cg_set_y(c, 11, 0, 200);
    cg_set_y(c, 12, 0, 110); /* p3 (read only on full p-side) */
    cg_set_y(c, 13, 0, 112); /* p2: |p2-p0| == beta -> strict reject */
    cg_set_y(c, 14, 0, 118); /* p1 */
    cg_set_y(c, 15, 0, 120); /* p0 */
    cg_set_y(c, 16, 0, 124); /* q0 */
    cg_set_y(c, 17, 0, 126); /* q1 */
    cg_set_y(c, 18, 0, 130); /* q2: |q2-q0| < beta -> full q-side */
    cg_set_y(c, 19, 0, 132); /* q3 */

    ref_luma_thresholds(&c->d[1], NULL, &c->d[0], 0, 1, th);
    TASK_CHECK(th[REF_EDGE_LEFT].alpha == 25);
    TASK_CHECK(th[REF_EDGE_LEFT].beta == 8);

    TASK_CHECK(cg_run_compare(c, "threshold_gate_strong"));

    /* p-side takes the simple two-tap path (p2 condition is an equality
     * against the strict beta test): col15 = (2*118+120+126+2)>>2 = 121. */
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 15, 0), 121, "strong p simple"));
    /* q-side full path with the q3 neighbour update:
     * col16 = (118 + 2*(120+124+126) + 130 + 4)>>3 = 124
     * col17 = ((120+124+126) + 130 + 2)>>2 = 125. */
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 16, 0), 124, "strong q0 full"));
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 17, 0), 125, "strong q1 full"));
    /* Rejected edge pixels are preserved exactly. */
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 7, 0), 10, "alpha reject p0"));
    TASK_CHECK(check_u8_eq(cg_prod_y(c, 8, 0), 240, "alpha reject q0"));
    cg_free(c);
    return 0;
}

/* ------------------------------------------------------------------ */
/* order group                                                         */
/* ------------------------------------------------------------------ */

/* Dense cross-edge texture on a 3x3 intra grid.  Within every 4-row
 * group the reference (and production) commits all vertical edge writes
 * before the horizontal edge reads them; swapping that order is the
 * degeneration this case exists to catch.  The byte-exact whole-plane
 * compare is the content assertion; changed-probe checks prove the
 * intersections are actually exercised. */
static int case_order_cross_v_then_h(void) {
    cg_t *c = cg_new(3, 3);
    rng_t r = { 0x1234567u };
    unsigned mi, x, y;
    if (!c) return 1;

    for (mi = 0; mi < 9; mi++)
        mb_intra(&c->d[mi], 34, 0, 0, 0, mi / 3, 0);

    /* Block-grid texture with moderate 4x4 boundary contrasts and small
     * context gradients, so the dense intra edges (and the V-before-H
     * intersections) actually move many pixels. */
    for (y = 0; y < 48; y++)
        for (x = 0; x < 48; x++) {
            unsigned bx = x / 4, by = y / 4;
            unsigned base = 92 + ((bx * 11u + by * 7u +
                                   rng_u(&r) % 12u) % 76u);
            unsigned v = base + (x % 4) * 2u + (y % 4) * 2u;
            cg_set_y(c, x, y, v > 255 ? 255 : v);
        }

    TASK_CHECK(cg_run_compare(c, "order_cross_v_then_h"));
    TASK_CHECK(cg_y_changed(c, 0, 0, 47, 47) > 500);
    /* A concrete intersection probe must have been altered by filtering
     * (the ordered chain is what the reference reproduces byte exactly). */
    TASK_CHECK(cg_prod_y(c, 8, 4) != cg_init_y(c, 8, 4));
    TASK_CHECK(cg_prod_y(c, 20, 20) != cg_init_y(c, 20, 20));
    cg_free(c);
    return 0;
}

/* MB raster submission order plus outer sentinels and slice-adjacent
 * pixels on a 3x2 grid.  The runner verifies the head/tail canaries on
 * every run; here we additionally assert cross-MB chain movement. */
static int case_order_mb_raster_sentinels(void) {
    cg_t *c = cg_new(3, 2);
    rng_t r = { 0xabcdef01u };
    unsigned mi, x, y;
    if (!c) return 1;

    for (mi = 0; mi < 6; mi++)
        mb_intra(&c->d[mi], 32, 0, 0, 0, mi / 3, 0);

    for (y = 0; y < 32; y++)
        for (x = 0; x < 48; x++) {
            unsigned bx = x / 4, by = y / 4;
            unsigned base = 96 + ((bx * 7u + by * 11u +
                                   rng_u(&r) % 10u) % 70u);
            unsigned v = base + (x % 4) * 2u + (y % 4) * 2u;
            cg_set_y(c, x, y, v > 255 ? 255 : v);
        }
    for (y = 0; y < 16; y++)
        for (x = 0; x < 24; x++) {
            cg_set_cb(c, x, y, (unsigned)((rng_u(&r) % 120) + 60));
            cg_set_cr(c, x, y, (unsigned)((rng_u(&r) % 120) + 60));
        }

    TASK_CHECK(cg_run_compare(c, "order_mb_raster_sentinels"));
    TASK_CHECK(cg_y_changed(c, 0, 0, 47, 31) > 400);
    /* Cross-MB horizontal boundary band (y=14..17) carries the raster
     * order dependency between the top and bottom MB rows. */
    TASK_CHECK(cg_y_changed(c, 0, 14, 47, 17) > 20);
    cg_free(c);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public entry regression: hand-built Annex-B stream, 64x32 YUV420,  */
/* SPS/PPS + two IDR slices of I_PCM + two P slices mixing I_PCM and  */
/* zero-MV P_L0_16x16 MBs, with a idc=2 slice boundary in the P pic.  */
/* Decoded through h264bsdDecode / h264bsdNextOutputPicture and checked */
/* plane-by-plane against the independent reference.                  */
/* ------------------------------------------------------------------ */

typedef struct { uint8_t b[32768]; size_t bits; } ebits_t;

static void eb_bit(ebits_t *w, unsigned v) {
    if (w->bits >= sizeof(w->b) * 8) abort();
    if (v & 1u) w->b[w->bits / 8] |= (uint8_t)(1u << (7 - w->bits % 8));
    w->bits++;
}
static void eb_fixed(ebits_t *w, unsigned v, unsigned n) {
    while (n--) eb_bit(w, (v >> n) & 1u);
}
static void eb_ue(ebits_t *w, unsigned v) {
    unsigned n = 0, q = v + 1;
    while (q >> ++n) {}
    for (unsigned i = 1; i < n; i++) eb_bit(w, 0);
    eb_fixed(w, v + 1, n);
}
static void eb_se(ebits_t *w, int v) {
    eb_ue(w, v <= 0 ? (unsigned)(-2 * v) : (unsigned)(2 * v - 1));
}
static void eb_align0(ebits_t *w) { while (w->bits % 8) eb_bit(w, 0); }
static void eb_trailing(ebits_t *w) { eb_bit(w, 1); eb_align0(w); }

static void eb_nal(uint8_t *dst, size_t cap, size_t *n, unsigned h,
                   ebits_t *w) {
    unsigned zeros = 0;
    size_t nb = (w->bits + 7) / 8, i;
    if (*n + nb + 8 > cap) abort();
    dst[(*n)++] = 0; dst[(*n)++] = 0; dst[(*n)++] = 0;
    dst[(*n)++] = 1; dst[(*n)++] = (uint8_t)h;
    for (i = 0; i < nb; i++) {
        unsigned c = w->b[i];
        if (zeros >= 2 && c <= 3) { dst[(*n)++] = 3; zeros = 0; }
        dst[(*n)++] = (uint8_t)c;
        zeros = (c == 0) ? zeros + 1 : 0;
    }
    memset(w->b, 0, sizeof(w->b));
    w->bits = 0;
}

/* Deterministic, smooth-ish PCM content shared by the stream builder and
 * the reference input adapter (test content, not the deblock oracle).
 * Gentle local gradients keep the deblock gates reachable; the frame term
 * makes the I_PCM and copied-reference regions distinguishable. */
static unsigned e2e_pix(unsigned frame, unsigned plane, unsigned x,
                        unsigned y) {
    unsigned base = plane ? 30u : 0u;
    int v = (int)(48 + x * 2 + y * 3 + base + frame * 10);
    if (v < 16) v = 16;
    if (v > 235) v = 235;
    return (unsigned)v;
}

static void e2e_pcm_mb(ebits_t *w, unsigned frame, unsigned mb,
                       unsigned wmb, unsigned p_code) {
    unsigned mr = mb / wmb, mc = mb % wmb, p, y, x;
    eb_ue(w, p_code);          /* 25 in I slice -> I_PCM(31); 30 in P */
    eb_align0(w);
    for (p = 0; p < 3; p++) {
        unsigned side = p ? 8u : 16u;
        for (y = 0; y < side; y++)
            for (x = 0; x < side; x++)
                eb_fixed(w, e2e_pix(frame, p, mc * side + x,
                                    mr * side + y), 8);
    }
}

static void e2e_p_inter_mb(ebits_t *w) {
    eb_ue(w, 0);               /* mb_type = P_L0_16x16 (value+1) */
    eb_se(w, 0);               /* mvd_l0 hor */
    eb_se(w, 0);               /* mvd_l0 ver */
    eb_ue(w, 0);               /* coded_block_pattern codeNum 0 -> cbp 0 */
}

static void e2e_slice_header(ebits_t *w, unsigned first_mb,
                             unsigned slice_type, unsigned frame_num,
                             unsigned poc, int is_idr, int qp_delta,
                             unsigned idc, int alpha_div2, int beta_div2) {
    eb_ue(w, first_mb);
    eb_ue(w, slice_type);      /* 2=I, 0=P */
    eb_ue(w, 0);               /* pps id */
    eb_fixed(w, frame_num, 4);
    if (is_idr) eb_ue(w, 0);   /* idr_pic_id */
    eb_fixed(w, poc, 4);       /* pic_order_cnt_lsb */
    if (slice_type == 0) {
        eb_bit(w, 0);          /* num_ref_idx_active_override */
        eb_bit(w, 0);          /* ref_pic_list_reordering_flag_l0 */
    }
    if (is_idr) {
        eb_bit(w, 0);          /* no_output_of_prior_pics */
        eb_bit(w, 0);          /* long_term_reference */
    } else {
        eb_bit(w, 0);          /* adaptive_ref_pic_marking_mode */
    }
    eb_se(w, qp_delta);
    eb_ue(w, idc);
    if (idc != 1) {
        eb_se(w, alpha_div2);
        eb_se(w, beta_div2);
    }
}

static size_t build_e2e_stream(uint8_t *dst, size_t cap) {
    ebits_t w;
    size_t n = 0;
    unsigned k;
    memset(&w, 0, sizeof(w));

    /* SPS: Baseline, level 1.0, 4x2 MBs (64x32), 4-bit frame_num/POC. */
    eb_fixed(&w, 66, 8); eb_fixed(&w, 0, 8); eb_fixed(&w, 10, 8);
    eb_ue(&w, 0);              /* sps id */
    eb_ue(&w, 0);              /* log2_max_frame_num_minus4 */
    eb_ue(&w, 0);              /* pic_order_cnt_type 0 */
    eb_ue(&w, 0);              /* log2_max_pic_order_cnt_lsb_minus4 */
    eb_ue(&w, 2);              /* max_num_ref_frames */
    eb_bit(&w, 0);             /* gaps_in_frame_num_allowed */
    eb_ue(&w, 3);              /* pic_width_in_mbs_minus1 = 3 -> 4 */
    eb_ue(&w, 1);              /* pic_height_in_map_units_minus1 = 1 */
    eb_bit(&w, 1);             /* frame_mbs_only */
    eb_bit(&w, 1);             /* direct_8x8_inference */
    eb_bit(&w, 0);             /* frame_cropping */
    eb_bit(&w, 0);             /* vui_present */
    eb_trailing(&w);
    eb_nal(dst, cap, &n, 0x67, &w);

    /* PPS: CAVLC, deblock control present, chroma_qp_index_offset +2. */
    eb_ue(&w, 0); eb_ue(&w, 0);
    eb_bit(&w, 0);             /* entropy_coding_mode */
    eb_bit(&w, 0);             /* bottom_field_poc_present */
    eb_ue(&w, 0);              /* num_slice_groups_minus1 */
    eb_ue(&w, 0);              /* num_ref_idx_l0_default_active_minus1 */
    eb_ue(&w, 0);              /* num_ref_idx_l1_default_active_minus1 */
    eb_bit(&w, 0);             /* weighted_pred */
    eb_fixed(&w, 0, 2);        /* weighted_bipred_idc */
    eb_se(&w, 0);              /* pic_init_qp_minus26 -> QP 26 */
    eb_se(&w, 0);              /* pic_init_qs_minus26 */
    eb_se(&w, 2);              /* chroma_qp_index_offset */
    eb_bit(&w, 1);             /* deblocking_filter_control_present */
    eb_bit(&w, 0);             /* constrained_intra_pred */
    eb_bit(&w, 0);             /* redundant_pic_cnt_present */
    eb_trailing(&w);
    eb_nal(dst, cap, &n, 0x68, &w);

    /* IDR picture, slice A: MB 0..3 (top row), deblock on.  The slice
     * offset div2 values are constrained to [-6,6] by the slice-header
     * parser; the library doubles them into filterOffsetA/B (+12/+12). */
    e2e_slice_header(&w, 0, 2, 0, 0, 1, 0, 0, 6, 6);
    for (k = 0; k < 4; k++) e2e_pcm_mb(&w, 0, k, 4, 25);
    eb_trailing(&w);
    eb_nal(dst, cap, &n, 0x65, &w);

    /* IDR picture, slice B: MB 4..7 (bottom row), different legal offsets
     * (+12 alpha / +8 beta). */
    e2e_slice_header(&w, 4, 2, 0, 0, 1, 0, 0, 6, 4);
    for (k = 4; k < 8; k++) e2e_pcm_mb(&w, 0, k, 4, 25);
    eb_trailing(&w);
    eb_nal(dst, cap, &n, 0x65, &w);

    /* P picture, slice A: MB 0..3 top row, deblock on offsets +12/+8;
     * MB0/MB2 I_PCM, MB1/MB3 zero-MV P_L0_16x16.  Every MB in a P slice
     * starts with mb_skip_run = 0. */
    e2e_slice_header(&w, 0, 0, 1, 1, 0, 4, 0, 6, 4);
    eb_ue(&w, 0); e2e_pcm_mb(&w, 1, 0, 4, 30);
    eb_ue(&w, 0); e2e_p_inter_mb(&w);
    eb_ue(&w, 0); e2e_pcm_mb(&w, 1, 2, 4, 30);
    eb_ue(&w, 0); e2e_p_inter_mb(&w);
    eb_trailing(&w);
    eb_nal(dst, cap, &n, 0x61, &w);

    /* P picture, slice B: MB 4..7 bottom row, idc=2 (cross-slice outer
     * edges disabled; inner edges still filtered), offsets +8/+4. */
    e2e_slice_header(&w, 4, 0, 1, 1, 0, 4, 2, 4, 2);
    eb_ue(&w, 0); e2e_pcm_mb(&w, 1, 4, 4, 30);
    eb_ue(&w, 0); e2e_p_inter_mb(&w);
    eb_ue(&w, 0); e2e_pcm_mb(&w, 1, 6, 4, 30);
    eb_ue(&w, 0); e2e_p_inter_mb(&w);
    eb_trailing(&w);
    eb_nal(dst, cap, &n, 0x61, &w);

    return n;
}

#define E2E_PIC_BYTES 3072u  /* 64*32 Y (2048) + two 32*16 chroma (512) */

static int e2e_drain(storage_t *dec, uint8_t pics[][E2E_PIC_BYTES],
                     unsigned idr_flags[], unsigned err_flags[],
                     unsigned *count) {
    u32 id, is_idr, errs;
    u8 *p;
    while ((p = h264bsdNextOutputPicture(dec, &id, &is_idr, &errs)) != NULL) {
        if (*count >= 4) return 0;
        memcpy(pics[*count], p, E2E_PIC_BYTES);
        idr_flags[*count] = is_idr;
        err_flags[*count] = errs;
        (*count)++;
    }
    return 1;
}

/* Fill the 64x32 planar block for an all-I_PCM frame using e2e_pix. */
static void e2e_fill_pcm_frame(uint8_t *block, unsigned frame) {
    unsigned mb, p, y, x;
    size_t base[3] = {0, 2048, 2048 + 512};
    unsigned stride[3] = {64, 32, 32};
    for (mb = 0; mb < 8; mb++) {
        unsigned mr = mb / 4, mc = mb % 4;
        for (p = 0; p < 3; p++) {
            unsigned side = p ? 8u : 16u;
            for (y = 0; y < side; y++)
                for (x = 0; x < side; x++)
                    block[base[p] + (size_t)(mr * side + y) * stride[p] +
                          (mc * side + x)] =
                        (uint8_t)e2e_pix(frame, p, mc * side + x,
                                          mr * side + y);
        }
    }
}

static int case_public_decode_mixed_slices(void) {
    uint8_t *stream = (uint8_t *)malloc(65536);
    uint8_t *idr_in = (uint8_t *)malloc(E2E_PIC_BYTES);
    uint8_t *idr_ref = (uint8_t *)malloc(E2E_PIC_BYTES);
    uint8_t *p_in = (uint8_t *)calloc(1, E2E_PIC_BYTES);
    uint8_t *p_ref = (uint8_t *)malloc(E2E_PIC_BYTES);
    uint8_t pics[4][E2E_PIC_BYTES];
    unsigned idr_flags[4] = {0}, err_flags[4] = {0};
    unsigned pic_count = 0, idr_slot = 99, p_slot = 99;
    size_t n, off = 0;
    unsigned steps = 0, i;
    storage_t dec;
    int rc = 1;

    if (!stream || !idr_in || !idr_ref || !p_in || !p_ref) goto out;
    n = build_e2e_stream(stream, 65536);
    TASK_CHECK(n > 100 && n < 65536);

    TASK_CHECK(h264bsdInit(&dec, HANTRO_FALSE) == HANTRO_OK);
    while (off < n) {
        u32 used = 0, r;
        if (++steps > 200) { fprintf(stderr, "E2E no progress\n"); goto shutdown; }
        r = h264bsdDecode(&dec, stream + off, (u32)(n - off), 0, &used);
        if (r == H264BSD_ERROR || r == H264BSD_PARAM_SET_ERROR ||
            r == H264BSD_MEMALLOC_ERROR) {
            fprintf(stderr, "E2E decode result=%u at off=%zu\n", r, off);
            goto shutdown;
        }
        if (used > n - off) goto shutdown;
        off += used;
        if (!e2e_drain(&dec, pics, idr_flags, err_flags, &pic_count))
            goto shutdown;
    }
    h264bsdFlushBuffer(&dec);
    e2e_drain(&dec, pics, idr_flags, err_flags, &pic_count);

    TASK_CHECK(pic_count == 2);
    for (i = 0; i < pic_count; i++) {
        TASK_CHECK(err_flags[i] == 0);
        if (idr_flags[i]) idr_slot = i; else p_slot = i;
    }
    TASK_CHECK(idr_slot == 0 || idr_slot == 1);
    TASK_CHECK(p_slot == 0 || p_slot == 1);
    TASK_CHECK(idr_slot != p_slot);

    /* ---- Independent reference for the IDR (all I_PCM, qpY=0 quirk) ---- */
    e2e_fill_pcm_frame(idr_in, 0);
    memcpy(idr_ref, idr_in, E2E_PIC_BYTES);
    {
        ref_mb_t d[8];
        ref_grid_t g;
        for (i = 0; i < 8; i++) {
            memset(&d[i], 0, sizeof(d[i]));
            d[i].intra = 1; d[i].part = (int)I_PCM;
            d[i].qp_y = 0; d[i].chroma_off = 2;
            d[i].slice_id = (int)(i / 4);
            d[i].idc = 0;
            /* Legal stream offsets: slice A div2 (6,6)->(12,12);
             * slice B div2 (6,4)->(12,8). */
            d[i].off_a = (i < 4) ? 12 : 12;
            d[i].off_b = (i < 4) ? 12 : 8;
            d[i].nb[0][0].coeff = 1;
        }
        memset(&g, 0, sizeof(g));
        g.wmb = 4; g.hmb = 2;
        g.y = idr_ref; g.cb = idr_ref + 2048; g.cr = idr_ref + 2560;
        g.mb = d;
        deblock_ref_run(&g);
    }
    for (i = 0; i < E2E_PIC_BYTES; i++)
        if (idr_ref[i] != pics[idr_slot][i]) {
            fprintf(stderr, "E2E_IDR_DIFF byte=%u ref=%u dec=%u\n", i,
                    idr_ref[i], pics[idr_slot][i]);
            TASK_CHECK(0);
            goto shutdown;
        }
    {
        unsigned changed = 0;
        for (i = 0; i < E2E_PIC_BYTES; i++)
            if (idr_ref[i] != idr_in[i]) changed++;
        /* Every IDR MB is I_PCM, whose storage qpY is forced to 0 by the
         * decoder; with the legal +/-6 div2 offset window the threshold
         * indices stay inside the zero-alpha/beta region, so the IDR
         * deblock is a verified no-op (the byte compare above is the real
         * content regression).  The P picture below carries the active
         * mixed I/P filtering. */
        TASK_CHECK(changed == 0);
    }

    /* ---- P picture pre-deblock image: PCM MBs + zero-MV copies of the
     * independently filtered IDR reference at the same positions. ---- */
    e2e_fill_pcm_frame(p_in, 1); /* fills ALL MBs with frame1 PCM first */
    /* Overwrite the four P_L0_16x16 MBs (1,3,5,7) with IDR copies. */
    {
        unsigned mb;
        for (mb = 0; mb < 8; mb++) {
            if (mb % 2 == 0) continue; /* even MBs are I_PCM */
            unsigned mr = mb / 4, mc = mb % 4, p, y, x;
            size_t base[3] = {0, 2048, 2560};
            unsigned stride[3] = {64, 32, 32}, side[3] = {16, 8, 8};
            for (p = 0; p < 3; p++)
                for (y = 0; y < side[p]; y++)
                    for (x = 0; x < side[p]; x++) {
                        size_t idx = base[p] +
                            (size_t)(mr * side[p] + y) * stride[p] +
                            (mc * side[p] + x);
                        p_in[idx] = idr_ref[idx];
                    }
        }
    }
    memcpy(p_ref, p_in, E2E_PIC_BYTES);
    {
        ref_mb_t d[8];
        ref_grid_t g;
        for (i = 0; i < 8; i++) {
            int pcm = (i % 2 == 0);
            memset(&d[i], 0, sizeof(d[i]));
            d[i].intra = pcm ? 1 : 0;
            d[i].part = pcm ? (int)I_PCM : (int)P_L0_16x16;
            /* P slices carry slice_qp_delta +4 over picInitQp 26. */
            d[i].qp_y = pcm ? 0 : 30;
            d[i].chroma_off = 2;
            d[i].slice_id = (int)(i / 4);   /* 0 top slice A, 1 bottom B */
            d[i].idc = (i < 4) ? 0 : 2;
            /* Slice A div2 (6,4)->offs (12,8); slice B (4,2)->(8,4). */
            d[i].off_a = (i < 4) ? 12 : 8;
            d[i].off_b = (i < 4) ? 8 : 4;
        }
        memset(&g, 0, sizeof(g));
        g.wmb = 4; g.hmb = 2;
        g.y = p_ref; g.cb = p_ref + 2048; g.cr = p_ref + 2560;
        g.mb = d;
        deblock_ref_run(&g);
    }
    for (i = 0; i < E2E_PIC_BYTES; i++)
        if (p_ref[i] != pics[p_slot][i]) {
            fprintf(stderr, "E2E_P_DIFF byte=%u ref=%u dec=%u\n", i,
                    p_ref[i], pics[p_slot][i]);
            TASK_CHECK(0);
            goto shutdown;
        }
    {
        unsigned changed = 0;
        for (i = 0; i < E2E_PIC_BYTES; i++)
            if (p_ref[i] != p_in[i]) changed++;
        TASK_CHECK(changed > 0);
    }
    rc = 0;

shutdown:
    h264bsdShutdown(&dec);
out:
    free(stream); free(idr_in); free(idr_ref); free(p_in); free(p_ref);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Registration (consumed by task_support/driver.c; no main here)      */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "strength", "intra_grid_dense",            case_strength_intra_grid },
    { "strength", "outer_strength_rules",        case_strength_outer_rules },
    { "strength", "partition_shortcut_branches", case_strength_partitions },
    { "strength", "slice_idc_gating",            case_strength_slice_gating },
    { "threshold", "luma_tc_strong_numbers",    case_threshold_luma_tc },
    { "threshold", "chroma_qp_map_order",        case_threshold_chroma_map },
    { "threshold", "alpha_beta_gate_strong",     case_threshold_gate_strong },
    { "order", "cross_edge_vertical_then_horizontal",
                                                 case_order_cross_v_then_h },
    { "order", "mb_raster_order_and_sentinels",  case_order_mb_raster_sentinels },
    { "order", "public_decode_mixed_slices",     case_public_decode_mixed_slices },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
