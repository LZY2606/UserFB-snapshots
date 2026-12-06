/*
 * deblock_contract.c - Independent whole-picture numerical regression for
 * the portable C deblocking path of h264bsd (h264bsdFilterPicture).
 *
 * The registered cases are driven by task_support/driver.c through
 * task_support/check.h (TASK_CHECK).  This file intentionally defines no
 * main().  It contains:
 *
 *   - a test input adapter that maps the reference's natural raster 4x4
 *     coordinates into the decoder's internal mbStorage_t block numbering
 *     (the mapping is written here, independently of the production
 *     mb4x4Index table, and the reference module never uses it);
 *   - a guard-wrapped real image_t / mbStorage_t grid harness that calls
 *     the production entry h264bsdFilterPicture and compares every Y/Cb/Cr
 *     sample with tests/deblock_ref.h;
 *   - strength / threshold / order case groups (each with several named
 *     cases);
 *   - one public-entry regression that builds a small hand-written
 *     Annex-B stream (I_PCM IDR + a two-slice mixed I/P picture with
 *     deblocking enabled), drives h264bsdDecode -> h264bsdNextOutputPicture
 *     and checks all three planes with the same independent reference.
 *
 * C99 and the standard library only; no external decoder, video files or
 * network access.
 */
#include "check.h"
#include "deblock_ref.h"

#include "h264bsd_decoder.h"
#include "h264bsd_deblocking.h"
#include "h264bsd_macroblock_layer.h"
#include "h264bsd_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ====================================================================== */
/* 1. Coordinate / block-index adaptation                                  */
/* ====================================================================== */

/* Natural raster 4x4 cell index r = cy*4+cx inside a MB -> decoder block
 * index used by mbStorage_t.mv / totalCoeff / the refAddr quadrant.
 *
 * The H.264 residual block order walks 2x2 groups:
 *   natural positions (cx,cy) and the decoder index placed there are
 *     (0,0)->0  (1,0)->1  (2,0)->4  (3,0)->5
 *     (0,1)->2  (1,1)->3  (2,1)->6  (3,1)->7 ...
 * This permutation is re-derived here in the adapter only; the reference
 * works purely in natural coordinates and never shares this table. */
static const unsigned DC_NAT_TO_DEC[16] = {
    0, 1, 4, 5,
    2, 3, 6, 7,
    8, 9, 12, 13,
    10, 11, 14, 15
};

static mbType_e dc_part_to_mbtype(int part) {
    switch (part) {
    case DB_P16X16: return P_L0_16x16;
    case DB_P16X8:  return P_L0_L0_16x8;
    case DB_P8X16:  return P_L0_L0_8x16;
    case DB_P8X8:   return P_8x8;
    default:        return I_16x16_0_0_0; /* DB_INTRA */
    }
}

/* Canonical natural raster cell of each decoder refAddr quadrant q
 * (decoder blocks d=4q..4q+3 correspond to the natural 2x2 8x8 groups). */
static const unsigned DC_QUAD_CELL[4] = { 0u, 2u, 8u, 10u };

/* Fill a contiguous raster mbStorage_t grid from the natural-coordinate
 * reference grid.  Reference identities are backed by distinct real storage
 * buffers (same refPic numeric value everywhere on purpose).  refAddr is
 * filled at 8x8 quadrant granularity, exactly as the production strength
 * code indexes refAddr[blockIndex >> 2]. */
static void dc_adapt_grid(const db_grid_t *g, mbStorage_t *mbs,
                          uint8_t ref_store[8][128]) {
    unsigned n = g->mbw * g->mbh;
    unsigned i, r, q;
    for (i = 0; i < n; ++i) {
        const db_mb_t *m = &g->mb[i];
        mbStorage_t *p = &mbs[i];
        memset(p, 0, sizeof(*p));
        p->mbType = dc_part_to_mbtype(m->part);
        p->sliceId = m->slice_id;
        p->disableDeblockingFilterIdc = m->idc;
        p->filterOffsetA = m->off_a;
        p->filterOffsetB = m->off_b;
        p->qpY = m->qp_y;
        p->chromaQpIndexOffset = m->chroma_off;

        for (r = 0; r < 16; ++r) {
            unsigned d = DC_NAT_TO_DEC[r];
            p->mv[d].hor = (i16)m->cell[r].mv_h;
            p->mv[d].ver = (i16)m->cell[r].mv_v;
            p->totalCoeff[d] = (i16)(m->cell[r].coeff ? 1 : 0);
        }
        for (q = 0; q < 4; ++q) {
            int id = m->cell[DC_QUAD_CELL[q]].ref_id;
            if (id < 0 || id >= 8) id = 0;
            p->refAddr[q] = ref_store[id];
            p->refPic[q] = 0; /* identical numeric ref index; identity is ptr */
        }
    }
    for (i = 0; i < n; ++i) {
        unsigned col = i % g->mbw, row = i / g->mbw;
        mbs[i].mbA = col ? &mbs[i - 1] : NULL;
        mbs[i].mbB = row ? &mbs[i - g->mbw] : NULL;
        mbs[i].mbC = NULL;
        mbs[i].mbD = NULL;
    }
}

/* ====================================================================== */
/* 2. Guard-wrapped production harness                                    */
/* ====================================================================== */

#define DC_GUARD 128u

typedef struct {
    db_grid_t ref;            /* oracle grid, planes inside ref_packed */
    uint8_t *ref_packed;      /* pristine-working buffer for the oracle */
    uint8_t *initial;         /* exact pre-filter input copy */
    uint8_t *block;           /* front guard + image + back guard */
    uint8_t *prod;            /* block + DC_GUARD */
    db_grid_t prod_view;      /* read-only view of prod planes */
    mbStorage_t *mbs;
    uint8_t ref_store[8][128];
    unsigned mbw, mbh, packed;
    db_diff_t first;
    unsigned ndiff;
    unsigned changed_input;   /* production bytes differing from initial */
    int guards_ok;
} dc_harness_t;

/* direct plane accessors on a harness reference/prod view */
static unsigned dc_px(const db_grid_t *g, unsigned plane, unsigned x, unsigned y);
static unsigned dc_initial_px(const dc_harness_t *h, unsigned plane,
                              unsigned x, unsigned y);

static void dc_h_init(dc_harness_t *h, unsigned mbw, unsigned mbh) {
    memset(h, 0, sizeof(*h));
    h->mbw = mbw; h->mbh = mbh;
    h->packed = (unsigned)db_packed_size(mbw, mbh);
    h->ref_packed = (uint8_t *)malloc(h->packed);
    h->initial = (uint8_t *)malloc(h->packed);
    h->block = (uint8_t *)malloc(2u * DC_GUARD + h->packed);
    h->mbs = (mbStorage_t *)calloc((size_t)mbw * mbh, sizeof(mbStorage_t));
    if (!h->ref_packed || !h->initial || !h->block || !h->mbs) {
        fprintf(stderr, "dc harness alloc failure\n"); exit(2);
    }
    db_grid_attach(&h->ref, mbw, mbh, h->ref_packed);
    h->prod = h->block + DC_GUARD;
    db_grid_attach(&h->prod_view, mbw, mbh, h->prod);
}

static void dc_h_free(dc_harness_t *h) {
    free(h->ref_packed); free(h->initial); free(h->block); free(h->mbs);
}

/* Run production on a guarded copy and the independent reference on the
 * same initial content; compare all planes and sentinels.  Returns the
 * number of sample mismatches (0 == contract holds). */
static unsigned dc_h_run(dc_harness_t *h, const char *label) {
    unsigned i, g;
    image_t img;
    unsigned changed = 0;

    memcpy(h->initial, h->ref_packed, h->packed);
    for (g = 0; g < DC_GUARD; ++g) {
        h->block[g] = 0x5A;
        h->block[DC_GUARD + h->packed + g] = 0xA5;
    }
    memcpy(h->prod, h->ref_packed, h->packed);

    dc_adapt_grid(&h->ref, h->mbs, h->ref_store);

    memset(&img, 0, sizeof(img));
    img.data = h->prod;
    img.width = h->mbw;
    img.height = h->mbh;
    h264bsdFilterPicture(&img, h->mbs);

    /* sentinels must survive every production access */
    h->guards_ok = 1;
    for (g = 0; g < DC_GUARD; ++g) {
        if (h->block[g] != 0x5A ||
            h->block[DC_GUARD + h->packed + g] != 0xA5) {
            h->guards_ok = 0; break;
        }
    }

    /* how many image bytes the production filter actually moved */
    for (i = 0; i < h->packed; ++i)
        if (h->prod[i] != h->initial[i]) ++changed;
    h->changed_input = changed;

    /* independent oracle commits its own in-place sequential result */
    db_deblock_grid(&h->ref);

    h->ndiff = db_compare(&h->ref, &h->prod_view, &h->first);
    if (h->ndiff) {
        unsigned shown = 0;
        printf("FIRST_DIFF case=%s plane=%u x=%u y=%u ref=%u prod=%u "
               "total_diff=%u changed_input=%u guards_ok=%d\n",
               label, h->first.plane, h->first.x, h->first.y,
               h->first.expected, h->first.actual, h->ndiff,
               h->changed_input, h->guards_ok);
        /* list up to 24 mismatches for diagnosis */
        for (unsigned pl = 0; pl < 3 && shown < 24; ++pl) {
            unsigned w = pl ? h->mbw * 8u : h->mbw * 16u;
            unsigned hh = pl ? h->mbh * 8u : h->mbh * 16u;
            const uint8_t *rp = pl == 0 ? h->ref.y : pl == 1 ? h->ref.cb : h->ref.cr;
            const uint8_t *ap = pl == 0 ? h->prod_view.y :
                                pl == 1 ? h->prod_view.cb : h->prod_view.cr;
            unsigned rs = pl ? h->ref.cstride : h->ref.ystride;
            unsigned as = pl ? h->prod_view.cstride : h->prod_view.ystride;
            for (unsigned y = 0; y < hh && shown < 24; ++y)
                for (unsigned x = 0; x < w && shown < 24; ++x) {
                    unsigned rv = rp[(size_t)y * rs + x];
                    unsigned av = ap[(size_t)y * as + x];
                    if (rv != av) {
                        printf("  DIFF p%u (%u,%u) ref=%u prod=%u in=%u\n",
                               pl, x, y, rv, av,
                               dc_initial_px(h, pl, x, y));
                        ++shown;
                    }
                }
        }
    } else {
        printf("CONTRACT_OK case=%s samples=%u changed_input=%u guards_ok=%d\n",
               label, h->packed, h->changed_input, h->guards_ok);
    }
    return h->ndiff;
}

/* direct plane accessors on a harness reference/prod view */
static unsigned dc_px(const db_grid_t *g, unsigned plane, unsigned x, unsigned y) {
    if (plane == 0) return g->y[(size_t)y * g->ystride + x];
    if (plane == 1) return g->cb[(size_t)y * g->cstride + x];
    return g->cr[(size_t)y * g->cstride + x];
}
static void dc_put(db_grid_t *g, unsigned plane, unsigned x, unsigned y, unsigned v) {
    if (plane == 0) g->y[(size_t)y * g->ystride + x] = (uint8_t)v;
    else if (plane == 1) g->cb[(size_t)y * g->cstride + x] = (uint8_t)v;
    else g->cr[(size_t)y * g->cstride + x] = (uint8_t)v;
}
static void dc_fill_plane(db_grid_t *g, unsigned plane, unsigned v) {
    if (plane == 0)
        memset(g->y, (int)v, (size_t)g->ystride * g->mbh * 16u);
    else
        memset(plane == 1 ? g->cb : g->cr, (int)v,
               (size_t)g->cstride * g->mbh * 8u);
}

/* Read a sample from the pristine pre-filter packed copy using the same
 * plane layout/strides as the attached grids. */
static unsigned dc_initial_px(const dc_harness_t *h, unsigned plane,
                              unsigned x, unsigned y) {
    size_t ysize = (size_t)h->prod_view.ystride * h->mbh * 16u;
    size_t csize = (size_t)h->prod_view.cstride * h->mbh * 8u;
    size_t off = plane == 0 ? 0 : (plane == 1 ? ysize : ysize + csize);
    unsigned stride = plane ? h->prod_view.cstride : h->prod_view.ystride;
    return h->initial[off + (size_t)y * stride + x];
}

/* Deterministic smooth structured texture: a low gradient with modest
 * steps at the 4x4 luma / 2x2 chroma block grids, so the deblock gates
 * pass on many edges while the content stays rich and reproducible.  The
 * key mechanism cases overwrite their probe edges with hand-profiled data. */
static unsigned dc_tex(unsigned seed, unsigned plane, unsigned x, unsigned y) {
    if (plane == 0) {
        int v = 64 + (int)(seed % 32u) + (int)x * 2 + (int)y * 3
              + (int)(x / 4u) * 6 + (int)(y / 4u) * 4;
        return (unsigned)db_clampi(v, 0, 255);
    } else {
        int v = 72 + (int)(seed % 24u) + (int)x * 2 + (int)y * 2
              + (int)(x / 2u) * 3 + (int)(y / 2u) * 3;
        return (unsigned)db_clampi(v, 0, 255);
    }
}

/* Fill every sample of a grid with dc_tex. */
static void dc_fill_texture(db_grid_t *g, unsigned seed) {
    unsigned pl, x, y;
    for (pl = 0; pl < 3; ++pl) {
        unsigned w = pl ? g->mbw * 8u : g->mbw * 16u;
        unsigned h = pl ? g->mbh * 8u : g->mbh * 16u;
        for (y = 0; y < h; ++y)
            for (x = 0; x < w; ++x)
                dc_put(g, pl, x, y, dc_tex(seed, pl, x, y));
    }
}

/* Configure one MB descriptor with uniform partition attributes. */
static void dc_mb_set(db_mb_t *m, unsigned slice, unsigned idc, int part,
                      unsigned qp, int cqio, int oa, int ob) {
    unsigned r;
    memset(m, 0, sizeof(*m));
    m->slice_id = slice; m->idc = idc; m->part = part;
    m->qp_y = qp; m->chroma_off = cqio; m->off_a = oa; m->off_b = ob;
    for (r = 0; r < 16; ++r) {
        m->cell[r].coeff = 0;
        m->cell[r].mv_h = 0; m->cell[r].mv_v = 0;
        m->cell[r].ref_id = 0;
    }
}

/* ====================================================================== */
/* 3. STRENGTH group cases                                                */
/* ====================================================================== */

/* S1: all-intra 2x2 grid: cross-MB outer edges get bS=4, inner edges
 * bS=3; the selected strengths must move recognizable pixels. */
static int case_strength_intra_grid(void) {
    dc_harness_t h;
    unsigned mbw = 2, mbh = 2, pl, y, moved_edge = 0;
    dc_h_init(&h, mbw, mbh);
    dc_fill_texture(&h.ref, 11);
    for (unsigned my = 0; my < mbh; ++my)
        for (unsigned mx = 0; mx < mbw; ++mx) {
            dc_mb_set(&h.ref.mb[my * mbw + mx], 0, 0, DB_INTRA, 26, 0, 0, 0);
        }
    TASK_CHECK(dc_h_run(&h, "strength_intra_grid") == 0);
    TASK_CHECK(h.guards_ok);
    TASK_CHECK(h.changed_input > 200);
    /* the central vertical cross-MB boundary (Y x=15/16, Cb/Cr x=7/8)
     * must leave recognizable changed samples on both sides */
    moved_edge = 0;
    for (y = 0; y < 32; ++y)
        if (dc_px(&h.prod_view, 0, 15, y) != dc_initial_px(&h, 0, 15, y) ||
            dc_px(&h.prod_view, 0, 16, y) != dc_initial_px(&h, 0, 16, y))
            ++moved_edge;
    TASK_CHECK(moved_edge >= 4);
    {
        /* per-plane activity: intra bS=3/4 edges move samples in all planes */
        unsigned py, px, cy_changed = 0, cc_changed = 0;
        for (py = 0; py < 32; ++py)
            for (px = 0; px < 32; ++px)
                if (dc_px(&h.prod_view, 0, px, py) != dc_initial_px(&h, 0, px, py))
                    ++cy_changed;
        for (py = 0; py < 16; ++py)
            for (px = 0; px < 16; ++px)
                for (pl = 1; pl <= 2; ++pl)
                    if (dc_px(&h.prod_view, pl, px, py) !=
                        dc_initial_px(&h, pl, px, py))
                        ++cc_changed;
        TASK_CHECK(cy_changed > 80);
        TASK_CHECK(cc_changed > 10);
    }
    dc_h_free(&h);
    return 0;
}

/* S2: one row of the four partition types; exercises every production
 * strength quick branch and the quarter-pel threshold boundary. */
static int case_strength_partitions(void) {
    dc_harness_t h;
    unsigned mbw = 4, mbh = 1, r;
    dc_h_init(&h, mbw, mbh);
    dc_fill_texture(&h.ref, 23);

    /* mi0: 16x16, uniform zero MV/ref; one residual cell lights edges */
    dc_mb_set(&h.ref.mb[0], 0, 0, DB_P16X16, 26, 0, 0, 0);
    h.ref.mb[0].cell[0].coeff = 1;   /* natural (0,0) */

    /* mi1: 16x8; top 8 rows ref0/mv0, bottom 8 rows ref1/mv_h=4 */
    dc_mb_set(&h.ref.mb[1], 0, 0, DB_P16X8, 26, 0, 0, 0);
    for (r = 0; r < 16; ++r) {
        unsigned cy = r / 4;
        if (cy >= 2) {
            h.ref.mb[1].cell[r].ref_id = 1;
            h.ref.mb[1].cell[r].mv_h = 4; /* exactly 4 quarter units */
        }
    }
    h.ref.mb[1].cell[10].coeff = 1;   /* natural (2,2) -> middle edge bS2 */

    /* mi2: 8x16; left cols ref0/mv0, right cols ref2/mv_v=4 */
    dc_mb_set(&h.ref.mb[2], 0, 0, DB_P8X16, 26, 0, 0, 0);
    for (r = 0; r < 16; ++r) {
        unsigned cx = r % 4;
        if (cx >= 2) {
            h.ref.mb[2].cell[r].ref_id = 2;
            h.ref.mb[2].cell[r].mv_v = 4;
        }
    }

    /* mi3: 8x8; per-cell rules incl. diff-3 (no strength) vs diff-4,
     * distinct ref identity and a residual cell */
    dc_mb_set(&h.ref.mb[3], 0, 0, DB_P8X8, 26, 0, 0, 0);
    for (r = 0; r < 16; ++r) {
        h.ref.mb[3].cell[r].ref_id = 0;
        h.ref.mb[3].cell[r].mv_h = (r % 2) ? 3 : 0; /* adjacent diff 3 */
    }
    h.ref.mb[3].cell[1].mv_h = 4;     /* edge r0-r1 now has diff 4 */
    /* distinct reference for the whole top-left 8x8 quadrant (natural
     * cells r {0,1,4,5}), as a P_8x8 sub-partition would share it */
    h.ref.mb[3].cell[0].ref_id = 3;
    h.ref.mb[3].cell[1].ref_id = 3;
    h.ref.mb[3].cell[4].ref_id = 3;
    h.ref.mb[3].cell[5].ref_id = 3;
    h.ref.mb[3].cell[9].coeff = 1;     /* natural (1,2) residual */

    TASK_CHECK(dc_h_run(&h, "strength_partitions") == 0);
    TASK_CHECK(h.guards_ok);
    TASK_CHECK(h.changed_input > 100);
    dc_h_free(&h);
    return 0;
}

/* S3: focused cross-MB outer-edge strength rules: residual -> 2, distinct
 * ref storage with identical refPic number -> 1, MV diff exactly 4 -> 1,
 * diff 3 / identical -> 0; every selected edge must leave a pixel trace. */
static int case_strength_outer_identity(void) {
    dc_harness_t h;
    unsigned mbw = 3, mbh = 1, y;
    dc_h_init(&h, mbw, mbh);
    dc_fill_texture(&h.ref, 37);

    /* mi0 left anchor: all-zero inter MB, ref id 0 */
    dc_mb_set(&h.ref.mb[0], 0, 0, DB_P16X16, 26, 0, 0, 0);

    /* mi1: left edge segments vs mi0:
     *  band v0: residual on mi1 cell r0 -> bS2
     *  band v1: distinct ref identity (ref 4 vs 0) -> bS1
     *  band v2: MV hor diff exactly 4 -> bS1
     *  band v3: identical -> bS0 */
    dc_mb_set(&h.ref.mb[1], 0, 0, DB_P8X8, 26, 0, 0, 0);
    h.ref.mb[1].cell[0].coeff = 1;
    /* band v1 left segment sits in the top-left 8x8 quadrant -> give that
     * whole quadrant a distinct reference identity (refAddr[0]) */
    h.ref.mb[1].cell[0].ref_id = 4;
    h.ref.mb[1].cell[1].ref_id = 4;
    h.ref.mb[1].cell[4].ref_id = 4;
    h.ref.mb[1].cell[5].ref_id = 4;
    h.ref.mb[1].cell[8].mv_h = 4;            /* natural (0,2) MV threshold */
    /* cell r12 (0,3) stays identical to mi0 c3 */

    /* mi2: left edge vs mi1 right column; force a diff-3 on the top
     * segment and a quadrant reference difference on the top-left quad */
    dc_mb_set(&h.ref.mb[2], 0, 0, DB_P8X8, 26, 0, 0, 0);
    h.ref.mb[2].cell[0].mv_h = 3;           /* vs mi1 r3 (c3,cy0) mv 0 */
    h.ref.mb[2].cell[0].ref_id = 5;
    h.ref.mb[2].cell[1].ref_id = 5;
    h.ref.mb[2].cell[4].ref_id = 5;
    h.ref.mb[2].cell[5].ref_id = 5;

    TASK_CHECK(dc_h_run(&h, "strength_outer_identity") == 0);
    TASK_CHECK(h.guards_ok);
    TASK_CHECK(h.changed_input > 50);
    /* The bS0 segment (mi1 L[3][0] at x=16, luma rows 13..15) is the only
     * writer of x=15/16 on those rows (the band's horizontal edge at y=12
     * touches only rows 11/12) -> bytes must stay exactly on the input. */
    for (y = 13; y < 16; ++y) {
        TASK_CHECK(dc_px(&h.prod_view, 0, 15, y) == dc_initial_px(&h, 0, 15, y));
        TASK_CHECK(dc_px(&h.prod_view, 0, 16, y) == dc_initial_px(&h, 0, 16, y));
    }
    dc_h_free(&h);
    return 0;
}

/* S4: sliceId + disableDeblockingFilterIdc gating on a 4x2 grid.
 * idc=2 blocks cross-slice outer edges but keeps same-slice outer and all
 * inner edges; idc=1 switches the whole MB off.  Disabled-edge pixels are
 * checked byte-for-byte against the input. */
static int case_strength_slice_gate(void) {
    dc_harness_t h;
    unsigned mbw = 4, mbh = 2, y, pl, x;
    dc_h_init(&h, mbw, mbh);
    dc_fill_texture(&h.ref, 51);

    /* top row: slice 0, idc 0 */
    for (unsigned mx = 0; mx < 4; ++mx)
        dc_mb_set(&h.ref.mb[mx], 0, 0, DB_P16X16, 26, 0, 0, 0);
    /* bottom row layout:
     * mi4 col0: slice1 idc0  -> cross-slice TOP allowed (idc ignores slice)
     * mi5 col1: slice1 idc2  -> cross-slice TOP blocked; left vs mi4 same
     *                          slice allowed; inner enabled
     * mi6 col2: slice2 idc2  -> TOP blocked; left vs mi5 cross-slice blocked
     * mi7 col3: slice2 idc1  -> whole MB disabled (outer + inner) */
    dc_mb_set(&h.ref.mb[4], 1, 0, DB_P16X16, 26, 0, 0, 0);
    dc_mb_set(&h.ref.mb[5], 1, 2, DB_P8X8, 26, 0, 0, 0);
    dc_mb_set(&h.ref.mb[6], 2, 2, DB_P8X8, 26, 0, 0, 0);
    dc_mb_set(&h.ref.mb[7], 2, 1, DB_P8X8, 26, 0, 0, 0);
    /* mi5: residual on its left-top boundary cell makes the same-slice
     * x=16 left edge (vs mi4) bS2, and cell5 lights an inner edge.
     * mi6: residual on an inner cell (idc2 keeps inner filtering live). */
    h.ref.mb[5].cell[0].coeff = 1;
    h.ref.mb[5].cell[5].coeff = 1;
    h.ref.mb[6].cell[9].coeff = 1;
    h.ref.mb[7].cell[10].coeff = 1; /* must be ignored: idc=1 */

    TASK_CHECK(dc_h_run(&h, "strength_slice_gate") == 0);
    TASK_CHECK(h.guards_ok);

    /* Blocked horizontal cross-slice TOP edges above mi5/mi6 (idc=2): the
     * p0 edge row y=15 is exclusively owned by that edge (no band-v3
     * vertical filter of the top row has strength; bottom band-v0 starts at
     * y=16), so every sample x=16..63 must equal the input. */
    for (x = 16; x < 64; ++x)
        TASK_CHECK(dc_px(&h.prod_view, 0, x, 15) == dc_initial_px(&h, 0, x, 15));
    /* The blocked vertical cross-slice edge at x=32 owned by mi6 (slice2 vs
     * mi5 slice1, idc=2): rows y=17/18 are away from horizontal-edge rows
     * (15/16 and 19/20) and from other vertical reaches -> x31/32 unchanged. */
    for (y = 17; y <= 18; ++y) {
        TASK_CHECK(dc_px(&h.prod_view, 0, 31, y) == dc_initial_px(&h, 0, 31, y));
        TASK_CHECK(dc_px(&h.prod_view, 0, 32, y) == dc_initial_px(&h, 0, 32, y));
    }
    /* idc=1 MB mi7 (x 48..63, y 16..31): an interior sample and its
     * left-boundary columns must be untouched. */
    for (y = 18; y <= 29; y += 3)
        for (x = 49; x <= 62; x += 7)
            TASK_CHECK(dc_px(&h.prod_view, 0, x, y) == dc_initial_px(&h, 0, x, y));
    for (y = 17; y <= 18; ++y) {
        TASK_CHECK(dc_px(&h.prod_view, 0, 47, y) == dc_initial_px(&h, 0, 47, y));
        TASK_CHECK(dc_px(&h.prod_view, 0, 48, y) == dc_initial_px(&h, 0, 48, y));
    }
    /* Allowed same-slice vertical edge x=16 between mi4/mi5 (owner mi5,
     * slice1, idc=2; forced bS2 by mi5 cell0 residual): band-v0 rows
     * y=16..19 must show boundary movement. */
    {
        unsigned moved = 0;
        for (y = 16; y < 20; ++y)
            if (dc_px(&h.prod_view, 0, 15, y) != dc_initial_px(&h, 0, 15, y) ||
                dc_px(&h.prod_view, 0, 16, y) != dc_initial_px(&h, 0, 16, y))
                ++moved;
        TASK_CHECK(moved >= 1);
    }
    /* chroma counterpart of the blocked horizontal edge: chroma p0 row
     * y=7 across chroma x=8..31 (MB cols 1..3) unchanged. */
    for (pl = 1; pl <= 2; ++pl)
        for (x = 8; x < 32; ++x)
            TASK_CHECK(dc_px(&h.prod_view, pl, x, 7) ==
                       dc_initial_px(&h, pl, x, 7));
    dc_h_free(&h);
    return 0;
}

/* ====================================================================== */
/* 4. THRESHOLD group cases                                               */
/* ====================================================================== */

/* T1: luma QP/offset thresholds with weak-filter tc clipping and alpha/
 * beta blocking.  A 2x1 grid with one deliberately profiled outer edge. */
static int case_threshold_luma_tc(void) {
    dc_harness_t h;
    unsigned mbw = 2, mbh = 1, y;
    dc_h_init(&h, mbw, mbh);
    dc_fill_plane(&h.ref, 0, 128);
    dc_fill_plane(&h.ref, 1, 128);
    dc_fill_plane(&h.ref, 2, 128);

    dc_mb_set(&h.ref.mb[0], 0, 0, DB_P16X16, 26, 0, 0, 0);
    /* owner mi1: QP 26, independent offsets; left outer edge vs mi0 qp26
     * -> thresholds equal inner (qp equal).  Force bS=1 via residual. */
    dc_mb_set(&h.ref.mb[1], 0, 0, DB_P8X8, 26, 0, 2, -1);
    h.ref.mb[1].cell[0].coeff = 1;

    /* Craft the x=16 outer vertical edge (band v0, rows 0..3) with a
     * hand-computed weak-filter profile.  Owner mi1 qpY=26, offA=+2 ->
     * indexA=28 (alpha=20, TC0[28]={1,1,2}); offB=-1 -> indexB=25
     * (beta=4).  The residual cell forces bS=2, whose tc0[1]=1 here, so
     * the base tc is 1.  The profile makes both p1/q1 neighbour updates
     * fire (each clipped to +/-tc) and increments the per-line tmp bound
     * to 3; the p0/q0 raw delta is exactly 3 and clips at tmp=3.
     * Hand arithmetic for every row (identical profile):
     *   p2=118 p1=119 p0=120 | q0=128 q1=129 q2=130
     *   p1' = 119 + clip((118+124-238)>>1=2, -1,1) = 120
     *   q1' = 129 + clip((130+124-258)>>1=-2,-1,1) = 128
     *   delta = clip((32-10+4)>>3=3, -3, 3) = 3
     *   p0' = 123, q0' = 125. */
    for (y = 0; y < 4; ++y) {
        dc_put(&h.ref, 0, 12, y, 117); /* p3 (weak path unused) */
        dc_put(&h.ref, 0, 13, y, 118); /* p2 */
        dc_put(&h.ref, 0, 14, y, 119); /* p1 */
        dc_put(&h.ref, 0, 15, y, 120); /* p0 */
        dc_put(&h.ref, 0, 16, y, 128); /* q0 */
        dc_put(&h.ref, 0, 17, y, 129); /* q1 */
        dc_put(&h.ref, 0, 18, y, 130); /* q2 */
        dc_put(&h.ref, 0, 19, y, 131); /* q3 (weak path unused) */
    }
    /* fill remaining luma rows/cols with a mild ramp so other edges behave */
    for (y = 4; y < 16; ++y)
        for (unsigned x = 0; x < 32; ++x)
            dc_put(&h.ref, 0, x, y, (uint8_t)(100 + ((x + y) % 40)));
    /* chroma flat-ish */
    for (y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 16; ++x)
            dc_put(&h.ref, 1, x, y, 128 + (int)(x % 5));
    for (y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 16; ++x)
            dc_put(&h.ref, 2, x, y, 128 + (int)(x % 5));

    TASK_CHECK(dc_h_run(&h, "threshold_luma_tc") == 0);
    TASK_CHECK(h.guards_ok);
    /* Concrete numeric tc-clipping / neighbour-update results at row 0 of
     * the planted edge (both planes? luma only here). */
    TASK_CHECK(dc_px(&h.prod_view, 0, 14, 0) == 120); /* p1 updated */
    TASK_CHECK(dc_px(&h.prod_view, 0, 15, 0) == 123); /* p0 +delta */
    TASK_CHECK(dc_px(&h.prod_view, 0, 16, 0) == 125); /* q0 -delta */
    TASK_CHECK(dc_px(&h.prod_view, 0, 17, 0) == 128); /* q1 updated */
    {
        unsigned moved = 0;
        for (y = 0; y < 4; ++y)
            if (dc_px(&h.prod_view, 0, 15, y) != dc_initial_px(&h, 0, 15, y) ||
                dc_px(&h.prod_view, 0, 16, y) != dc_initial_px(&h, 0, 16, y))
                ++moved;
        TASK_CHECK(moved == 4);
    }
    dc_h_free(&h);
    return 0;
}

/* T2: chroma QP mapping nonlinearity with +/- chromaQpIndexOffset and
 * independent filterOffsetA/B.  Edge E0 (owner qp31 vs neighbour qp29,
 * cqio=0) is the discriminator for the "average luma QP before mapping"
 * degeneration: correct per-side map + rounded average yields chroma index
 * 30 (alpha 25? see ref tables: DB_ALPHA[30]=25) whereas the wrong order
 * maps the luma average 30 through DB_QPC[30]=29 -> index 29. */
static int case_threshold_chroma_map(void) {
    dc_harness_t h;
    unsigned mbw = 4, mbh = 1, r, y, x, pl;
    dc_h_init(&h, mbw, mbh);
    dc_fill_texture(&h.ref, 61);

    /* mi0 qp29 (left anchor of E0) */
    dc_mb_set(&h.ref.mb[0], 0, 0, DB_P16X16, 29, 0, 0, 0);
    /* mi1 owner of E0: qp31 cqio0 offsets0; residual on boundary cell -> bS2 */
    dc_mb_set(&h.ref.mb[1], 0, 0, DB_P8X8, 31, 0, 0, 0);
    h.ref.mb[1].cell[0].coeff = 1;
    /* mi2 owner of E1: qp33 cqio+2 offA+1 offB-1 */
    dc_mb_set(&h.ref.mb[2], 0, 0, DB_P8X8, 33, 2, 1, -1);
    h.ref.mb[2].cell[0].coeff = 1;
    /* mi3 owner of E2: qp29 cqio-3 offsets0 (negative chroma offset) */
    dc_mb_set(&h.ref.mb[3], 0, 0, DB_P8X8, 29, -3, 0, 0);
    h.ref.mb[3].cell[0].coeff = 1;
    (void)r;

    /* E0 chroma discriminator probe at the x=8 outer vertical edge (rows
     * 0..1), bS=2.  Correct per-side chroma map + rounded average for
     * owner qp31 / neighbour qp29 (cqio=0): QPC[31]=30, QPC[29]=29,
     * qpAv=30 -> indexA=30 (alpha=25, beta=8, TC0[30]={1,1,2}; chroma
     * tc for bS2 = TC0[30][1]+1 = 2).  The "average luma QP then map"
     * degeneration yields QPC[(31+29+1)>>1=30]=29 -> indexA=29
     * (alpha=22; beta/tc coincide for this pair).  Row 0 profile (both
     * Cb and Cr) places the edge step at |p0-q0|=23, inside the alpha
     * gap (22,25]: the correct gate passes, the mutated gate closes and
     * the edge is left untouched.
     *   p1=122 p0=120 | q0=143 q1=141 ; neighbour diffs 2 < beta 8
     *   raw delta val = ((23<<2)+(122-141)+4)>>3 = 77>>3 = 9
     *   tc=2 -> delta 2 -> normal output (x7,y0)=122, (x8,y0)=141;
     *   mutated (gate closed) keeps (120,143). */
    dc_put(&h.ref, 1, 6, 0, 122);
    dc_put(&h.ref, 1, 7, 0, 120);
    dc_put(&h.ref, 1, 8, 0, 143);
    dc_put(&h.ref, 1, 9, 0, 141);
    dc_put(&h.ref, 1, 10, 0, 130);
    dc_put(&h.ref, 1, 11, 0, 130);
    dc_put(&h.ref, 2, 6, 0, 122);
    dc_put(&h.ref, 2, 7, 0, 120);
    dc_put(&h.ref, 2, 8, 0, 143);
    dc_put(&h.ref, 2, 9, 0, 141);
    dc_put(&h.ref, 2, 10, 0, 130);
    dc_put(&h.ref, 2, 11, 0, 130);
    /* row 1: a gate-passing profile that also exercises the edge */
    dc_put(&h.ref, 1, 7, 1, 128);
    dc_put(&h.ref, 1, 8, 1, 128);
    dc_put(&h.ref, 1, 6, 1, 126);
    dc_put(&h.ref, 1, 9, 1, 130);
    dc_put(&h.ref, 2, 7, 1, 128);
    dc_put(&h.ref, 2, 8, 1, 128);
    dc_put(&h.ref, 2, 6, 1, 126);
    dc_put(&h.ref, 2, 9, 1, 130);
    for (y = 0; y < 4; ++y) {
        dc_put(&h.ref, 0, 14, y, 120);
        dc_put(&h.ref, 0, 15, y, 124);
        dc_put(&h.ref, 0, 16, y, 130);  /* diff 6 */
        dc_put(&h.ref, 0, 17, y, 136);
        dc_put(&h.ref, 0, 18, y, 140);
    }
    (void)x;

    TASK_CHECK(dc_h_run(&h, "threshold_chroma_map") == 0);
    TASK_CHECK(h.guards_ok);
    /* Exact chroma per-side-mapping results at the alpha-gap discriminator
     * row for both Cb and Cr (under the average-luma-first degeneration
     * the gate closes and these stay 120/143). */
    for (pl = 1; pl <= 2; ++pl) {
        TASK_CHECK(dc_px(&h.prod_view, pl, 7, 0) == 122);
        TASK_CHECK(dc_px(&h.prod_view, pl, 8, 0) == 141);
    }
    dc_h_free(&h);
    return 0;
}

/* T3: strong filter (bS=4) on an intra cross-MB edge, exercising the
 * tmpFlag branch and the p2/p3 and q2/q3 neighbour updates on both sides. */
static int case_threshold_strong_neighbors(void) {
    dc_harness_t h;
    unsigned mbw = 2, mbh = 1, y, x;
    dc_h_init(&h, mbw, mbh);
    dc_fill_plane(&h.ref, 0, 128);
    dc_fill_plane(&h.ref, 1, 128);
    dc_fill_plane(&h.ref, 2, 128);
    dc_mb_set(&h.ref.mb[0], 0, 0, DB_INTRA, 26, 0, 0, 0);
    dc_mb_set(&h.ref.mb[1], 0, 0, DB_INTRA, 26, 0, 0, 0);

    /* Profile the x=16 strong vertical edge (rows 0..3) so that for the
     * first rows tmpFlag is true (|p0-q0| small) and the beta neighbour
     * tests pass, driving the six-sample strong update including x=12 and
     * x=19; make row 2 take the tmpFlag=false simple path. */
    for (y = 0; y < 4; ++y) {
        unsigned base = 120 + y * 2;
        dc_put(&h.ref, 0, 12, y, (uint8_t)(base - 8));  /* p3 */
        dc_put(&h.ref, 0, 13, y, (uint8_t)(base - 4));  /* p2 */
        dc_put(&h.ref, 0, 14, y, (uint8_t)(base - 2));  /* p1 */
        dc_put(&h.ref, 0, 15, y, (uint8_t)(base));      /* p0 */
        dc_put(&h.ref, 0, 16, y, (uint8_t)(base + (y == 2 ? 14 : 3))); /* q0 */
        dc_put(&h.ref, 0, 17, y, (uint8_t)(base + 4));  /* q1 */
        dc_put(&h.ref, 0, 18, y, (uint8_t)(base + 8));  /* q2 */
        dc_put(&h.ref, 0, 19, y, (uint8_t)(base + 12)); /* q3 */
        /* chroma strong edge at x=8 (two rows) */
        dc_put(&h.ref, 1, 6, y < 2 ? y : 0, 118);
    }
    for (y = 0; y < 2; ++y) {
        dc_put(&h.ref, 1, 6, y, 118);
        dc_put(&h.ref, 1, 7, y, 122);
        dc_put(&h.ref, 1, 8, y, 126);
        dc_put(&h.ref, 1, 9, y, 129);
        dc_put(&h.ref, 1, 10, y, 133);
        dc_put(&h.ref, 1, 11, y, 137);
        dc_put(&h.ref, 2, 6, y, 118);
        dc_put(&h.ref, 2, 7, y, 122);
        dc_put(&h.ref, 2, 8, y, 126);
        dc_put(&h.ref, 2, 9, y, 129);
        dc_put(&h.ref, 2, 10, y, 133);
        dc_put(&h.ref, 2, 11, y, 137);
    }
    /* give the rest of the luma MBs a non-flat but smooth fill */
    for (y = 4; y < 16; ++y)
        for (x = 0; x < 32; ++x)
            dc_put(&h.ref, 0, x, y, (uint8_t)(96 + ((x + 2 * y) % 64)));

    TASK_CHECK(dc_h_run(&h, "threshold_strong_neighbors") == 0);
    TASK_CHECK(h.guards_ok);
    /* the strong neighbour writes must reach the p2/p3 and q2/q3 columns */
    {
        unsigned touched = 0;
        for (y = 0; y < 4; ++y) {
            if (dc_px(&h.prod_view, 0, 12, y) != h.initial[y * 32 + 12]) ++touched;
            if (dc_px(&h.prod_view, 0, 13, y) != h.initial[y * 32 + 13]) ++touched;
            if (dc_px(&h.prod_view, 0, 18, y) != h.initial[y * 32 + 18]) ++touched;
            if (dc_px(&h.prod_view, 0, 19, y) != h.initial[y * 32 + 19]) ++touched;
        }
        TASK_CHECK(touched >= 1);
    }
    dc_h_free(&h);
    return 0;
}

/* T4: TOP-edge counterpart of T2's chroma mapping discriminator.  A 2x2
 * grid where the bottom-left owner MB (qp31, residual on its top-left
 * cell -> bS2) filters its top chroma edge against the top-left MB
 * (qp29).  The same alpha-gap step (|p0-q0|=23) distinguishes the correct
 * per-side map+rounded-average (indexA=30, alpha=25) from the
 * average-luma-first degeneration (indexA=29, alpha=22, gate closed).
 * This covers the FILTER_TOP_EDGE chroma branch independently of T2's
 * FILTER_LEFT_EDGE carrier. */
static int case_threshold_chroma_top_gate(void) {
    dc_harness_t h;
    unsigned mbw = 2, mbh = 2, pl, x;
    dc_h_init(&h, mbw, mbh);
    dc_fill_texture(&h.ref, 97);

    /* top row: mi0 qp29 anchor; mi1 qp26 inert */
    dc_mb_set(&h.ref.mb[0], 0, 0, DB_P16X16, 29, 0, 0, 0);
    dc_mb_set(&h.ref.mb[1], 0, 0, DB_P16X16, 26, 0, 0, 0);
    /* bottom row: mi2 (mx0,my1) owns the discriminating TOP edge */
    dc_mb_set(&h.ref.mb[2], 0, 0, DB_P8X8, 31, 0, 0, 0);
    h.ref.mb[2].cell[0].coeff = 1;
    dc_mb_set(&h.ref.mb[3], 0, 0, DB_P16X16, 26, 0, 0, 0);

    /* Chroma horizontal edge at global chroma row y=8 (boundary between
     * the two MB rows), segment c0 covering chroma x=0,1.  For each
     * column the profile mirrors T2's alpha-gap row: p1=row6=122,
     * p0=row7=120 (top MB side), q0=row8=143, q1=row9=141 (owner side). */
    for (pl = 1; pl <= 2; ++pl) {
        for (x = 0; x < 2; ++x) {
            dc_put(&h.ref, pl, x, 6, 122);
            dc_put(&h.ref, pl, x, 7, 120);
            dc_put(&h.ref, pl, x, 8, 143);
            dc_put(&h.ref, pl, x, 9, 141);
        }
    }

    TASK_CHECK(dc_h_run(&h, "threshold_chroma_top_gate") == 0);
    TASK_CHECK(h.guards_ok);
    for (pl = 1; pl <= 2; ++pl) {
        TASK_CHECK(dc_px(&h.prod_view, pl, 0, 7) == 122);
        TASK_CHECK(dc_px(&h.prod_view, pl, 0, 8) == 141);
        TASK_CHECK(dc_px(&h.prod_view, pl, 1, 7) == 122);
        TASK_CHECK(dc_px(&h.prod_view, pl, 1, 8) == 141);
    }
    dc_h_free(&h);
    return 0;
}

/* ====================================================================== */
/* 5. ORDER group cases                                                   */
/* ====================================================================== */

/* O1: within each 4-row band the horizontal edge must read the pixels just
 * written by the band's vertical edges.  Rich intra grid, V-first order
 * in the oracle; the swapped degeneration changes the result. */
static int case_order_band_readafterwrite(void) {
    dc_harness_t h;
    unsigned mbw = 2, mbh = 2;
    dc_h_init(&h, mbw, mbh);
    dc_fill_texture(&h.ref, 73);
    for (unsigned my = 0; my < mbh; ++my)
        for (unsigned mx = 0; mx < mbw; ++mx)
            dc_mb_set(&h.ref.mb[my * mbw + mx], 0, 0, DB_INTRA, 26, 0, 0, 0);
    TASK_CHECK(dc_h_run(&h, "order_band_readafterwrite") == 0);
    TASK_CHECK(h.guards_ok);
    TASK_CHECK(h.changed_input > 400);
    dc_h_free(&h);
    return 0;
}

/* O2: larger cross-MB raster-order walk with sentinels and disabled-edge
 * neighbourhood checks.  A 3x2 intra grid plus an idc=2 slice boundary
 * built into the descriptor set. */
static int case_order_crossmb_sentinels(void) {
    dc_harness_t h;
    unsigned mbw = 3, mbh = 2, g;
    dc_h_init(&h, mbw, mbh);
    dc_fill_texture(&h.ref, 89);
    for (unsigned mx = 0; mx < 3; ++mx)
        dc_mb_set(&h.ref.mb[mx], 0, 0, DB_INTRA, 26, 0, 0, 0);
    /* bottom row: same slice for cols 0,1; col2 starts another slice with
     * idc=2 so its top/left cross-slice outer edges are skipped while its
     * inner edges still run (order walk must still process earlier MBs). */
    dc_mb_set(&h.ref.mb[3], 0, 0, DB_INTRA, 26, 0, 0, 0);
    dc_mb_set(&h.ref.mb[4], 0, 0, DB_INTRA, 26, 0, 0, 0);
    dc_mb_set(&h.ref.mb[5], 1, 2, DB_INTRA, 26, 0, 0, 0);

    TASK_CHECK(dc_h_run(&h, "order_crossmb_sentinels") == 0);
    TASK_CHECK(h.guards_ok);
    /* back/front sentinels are checked inside harness_run via guards_ok;
     * re-verify the canary bytes explicitly here too */
    for (g = 0; g < DC_GUARD; ++g) {
        TASK_CHECK(h.block[g] == 0x5A);
        TASK_CHECK(h.block[DC_GUARD + h.packed + g] == 0xA5);
    }
    /* The blocked cross-slice LEFT edge of mi5 (x=32, slice1 vs mi4
     * slice0, idc=2) is the only writer of x31/32 at rows y=17/18
     * (mi5 inner vertical edges start at x=36 with weak reach x34..37;
     * the blocked TOP edge at y=16 only touches rows 15/16): those
     * samples must remain exactly the input.  The blocked TOP edge's
     * gating is covered byte-for-byte by the whole-plane compare above
     * and by the inert-top-row layout in case_strength_slice_gate. */
    TASK_CHECK(dc_px(&h.prod_view, 0, 31, 17) == dc_initial_px(&h, 0, 31, 17));
    TASK_CHECK(dc_px(&h.prod_view, 0, 32, 17) == dc_initial_px(&h, 0, 32, 17));
    TASK_CHECK(dc_px(&h.prod_view, 0, 31, 18) == dc_initial_px(&h, 0, 31, 18));
    TASK_CHECK(dc_px(&h.prod_view, 0, 32, 18) == dc_initial_px(&h, 0, 32, 18));
    TASK_CHECK(h.changed_input > 300);
    dc_h_free(&h);
    return 0;
}

/* ====================================================================== */
/* 6. Public entry regression: hand-built Annex-B mixed I/P multi-slice    */
/* ====================================================================== */

/* Gate-friendly coordinate texture shared by the stream writer (I_PCM
 * payloads) and the reference pre-image assembly.  The designed weak step
 * at luma y=16 / chroma y=8 is the cross-slice edge between the I_PCM top
 * slice and the high-QP P bottom slice. */
static unsigned dc_e2e_tex(unsigned plane, unsigned x, unsigned y) {
    if (plane == 0) {
        int v = 30 + 3 * (int)y + (int)((x * 5u) % 17u);
        if (y >= 16) v += 8;
        if ((x & 7u) == 3u) v += 12;
        return (unsigned)db_clampi(v, 0, 255);
    } else {
        int v = 24 + 2 * (int)y + (int)((x * 3u) % 9u);
        if (y >= 8) v += 4;
        if ((x & 3u) == 1u) v += 6;
        return (unsigned)db_clampi(v, 0, 255);
    }
}

/* Minimal Annex-B bit writer (same hand-rolled style as task_support/fixture
 * but independent; C99). */
typedef struct { uint8_t b[24576]; size_t bits; } dc_bits_t;
static void dcb_bit(dc_bits_t *w, unsigned v) {
    if (w->bits >= sizeof(w->b) * 8) { fprintf(stderr, "dc bit overflow\n"); exit(2); }
    if (v & 1u) w->b[w->bits / 8] |= (uint8_t)(1u << (7 - w->bits % 8));
    ++w->bits;
}
static void dcb_fixed(dc_bits_t *w, unsigned v, unsigned n) { while (n) dcb_bit(w, v >> --n); }
static void dcb_ue(dc_bits_t *w, unsigned v) {
    unsigned n = 0, q = v + 1;
    while (q >> ++n) {}
    for (unsigned i = 1; i < n; ++i) dcb_bit(w, 0);
    dcb_fixed(w, v + 1, n);
}
static void dcb_se(dc_bits_t *w, int v) { dcb_ue(w, v <= 0 ? (unsigned)(-2 * v) : (unsigned)(2 * v - 1)); }
static void dcb_align0(dc_bits_t *w) { while (w->bits % 8) dcb_bit(w, 0); }
static void dcb_trailing(dc_bits_t *w) { dcb_bit(w, 1); dcb_align0(w); }
static void dcb_nal(uint8_t *dst, size_t cap, size_t *n, unsigned header, dc_bits_t *w) {
    unsigned zeros = 0;
    if (*n + w->bits / 8 + 8 > cap) { fprintf(stderr, "dc nal cap\n"); exit(2); }
    dst[(*n)++] = 0; dst[(*n)++] = 0; dst[(*n)++] = 0; dst[(*n)++] = 1;
    dst[(*n)++] = (uint8_t)header;
    for (size_t i = 0; i < w->bits / 8; ++i) {
        unsigned c = w->b[i];
        if (zeros >= 2 && c <= 3) { dst[(*n)++] = 3; zeros = 0; }
        dst[(*n)++] = (uint8_t)c;
        zeros = (c == 0) ? zeros + 1 : 0;
    }
    memset(w, 0, sizeof(*w));
}

static void dcb_pcm(dc_bits_t *w, unsigned mx, unsigned my, unsigned code) {
    dcb_ue(w, code);          /* I-slice PCM code 25; P-slice PCM code 30 */
    dcb_align0(w);
    for (unsigned p = 0; p < 3; ++p) {
        unsigned side = p ? 8u : 16u;
        for (unsigned y = 0; y < side; ++y)
            for (unsigned x = 0; x < side; ++x)
                dcb_fixed(w, dc_e2e_tex(p, mx * side + x, my * side + y), 8);
    }
}

/* Build the 48x32 (3x2 MB) contract stream:
 *  SPS/PPS (deblock control present, QP init 26, chroma offset 0);
 *  IDR picture: one slice, six I_PCM, deblock idc=0 offsets 0;
 *  P picture slice A (first_mb 0): top row three I_PCM MBs (P slice);
 *  P picture slice B (first_mb 3): bottom row three explicit P_L0_16x16
 *     at slice QP 48 (slice_qp_delta +22), zero MVD, no residual,
 *     referencing the IDR at zero motion. */
static size_t dc_build_stream(uint8_t *dst, size_t cap) {
    const unsigned MBW = 3, MBH = 2;
    size_t n = 0;
    dc_bits_t w;
    memset(&w, 0, sizeof(w));

    /* SPS */
    dcb_fixed(&w, 66, 8); dcb_fixed(&w, 0, 8); dcb_fixed(&w, 10, 8);
    dcb_ue(&w, 0);                 /* sps id */
    dcb_ue(&w, 0);                 /* log2_max_frame_num_minus4 */
    dcb_ue(&w, 0);                 /* poc type 0 */
    dcb_ue(&w, 0);                 /* log2_max_poc_lsb_minus4 */
    dcb_ue(&w, 1);                 /* max_num_ref_frames */
    dcb_bit(&w, 0);               /* gaps allowed */
    dcb_ue(&w, MBW - 1);
    dcb_ue(&w, MBH - 1);
    dcb_bit(&w, 1);               /* frame_mbs_only */
    dcb_bit(&w, 1);               /* direct_8x8_inference */
    dcb_bit(&w, 0);               /* no crop */
    dcb_bit(&w, 0);               /* no vui */
    dcb_trailing(&w); dcb_nal(dst, cap, &n, 0x67, &w);

    /* PPS */
    dcb_ue(&w, 0); dcb_ue(&w, 0);
    dcb_bit(&w, 0);               /* CAVLC */
    dcb_bit(&w, 0);               /* no bottom-field POC */
    dcb_ue(&w, 0);                /* one slice group */
    dcb_ue(&w, 0);                /* l0 default active minus 1 */
    dcb_ue(&w, 0);                /* l1 default active minus 1 */
    dcb_bit(&w, 0);               /* weighted pred off */
    dcb_fixed(&w, 0, 2);          /* weighted bipred idc */
    dcb_se(&w, 0);                /* pic_init_qp_minus26 */
    dcb_se(&w, 0);                /* pic_init_qs_minus26 */
    dcb_se(&w, 0);                /* chroma_qp_index_offset */
    dcb_bit(&w, 1);               /* deblocking control present */
    dcb_bit(&w, 0);               /* constrained intra */
    dcb_bit(&w, 0);               /* no redundant pic cnt */
    dcb_trailing(&w); dcb_nal(dst, cap, &n, 0x68, &w);

    /* IDR: six I_PCM, deblock enabled */
    dcb_ue(&w, 0); dcb_ue(&w, 2); dcb_ue(&w, 0);
    dcb_fixed(&w, 0, 4);          /* frame_num */
    dcb_ue(&w, 0);                /* idr_pic_id */
    dcb_fixed(&w, 0, 4);          /* poc lsb */
    dcb_bit(&w, 0); dcb_bit(&w, 0);
    dcb_se(&w, 0);                /* slice_qp_delta */
    dcb_ue(&w, 0);                /* disable_deblocking_filter_idc=0 */
    dcb_se(&w, 0); dcb_se(&w, 0); /* alpha/beta div2 offsets */
    for (unsigned my = 0; my < MBH; ++my)
        for (unsigned mx = 0; mx < MBW; ++mx)
            dcb_pcm(&w, mx, my, 25);
    dcb_trailing(&w); dcb_nal(dst, cap, &n, 0x65, &w);

    /* P slice A: top row I_PCM inside a P slice (PCM mb code 30) */
    dcb_ue(&w, 0);                /* first_mb */
    dcb_ue(&w, 0);                /* slice type P */
    dcb_ue(&w, 0);                /* pps */
    dcb_fixed(&w, 1, 4);          /* frame_num */
    dcb_fixed(&w, 4, 4);          /* poc lsb */
    dcb_bit(&w, 0);               /* num_ref_idx_active_override */
    dcb_bit(&w, 0);               /* ref pic list reordering flag L0 */
    dcb_bit(&w, 0);               /* adaptive ref pic marking */
    dcb_se(&w, 0);                /* slice qp delta */
    dcb_ue(&w, 0);                /* deblock idc 0 */
    dcb_se(&w, 0); dcb_se(&w, 0);
    for (unsigned mx = 0; mx < MBW; ++mx) {
        dcb_ue(&w, 0);            /* mb_skip_run 0 */
        dcb_pcm(&w, mx, 0, 30);
    }
    dcb_trailing(&w); dcb_nal(dst, cap, &n, 0x61, &w);

    /* P slice B: bottom row three P_L0_16x16 at QP 48 */
    dcb_ue(&w, MBW);              /* first_mb = 3 */
    dcb_ue(&w, 0);                /* P */
    dcb_ue(&w, 0);                /* pps */
    dcb_fixed(&w, 1, 4);
    dcb_fixed(&w, 4, 4);
    dcb_bit(&w, 0);
    dcb_bit(&w, 0);
    dcb_bit(&w, 0);
    dcb_se(&w, 22);               /* 26 + 22 = 48 */
    dcb_ue(&w, 0);
    dcb_se(&w, 0); dcb_se(&w, 0);
    for (unsigned i = 0; i < MBW; ++i) {
        dcb_ue(&w, 0);            /* mb_skip_run */
        dcb_ue(&w, 0);            /* mb_type coded 0 -> P_L0_16x16 */
        dcb_se(&w, 0); dcb_se(&w, 0); /* zero MVD */
        dcb_ue(&w, 0);            /* inter CBP codeNum 0 */
    }
    dcb_trailing(&w); dcb_nal(dst, cap, &n, 0x61, &w);

    return n;
}

static int case_e2e_decode_mixed_slices(void) {
    static uint8_t stream[32768];
    size_t n = dc_build_stream(stream, sizeof(stream));
    storage_t dec;
    uint8_t *pic_copy[4] = {0,0,0,0};
    uint8_t *pic_raw[4] = {0,0,0,0};
    unsigned pic_n = 0, steps = 0;
    size_t off = 0;
    int rc;

    TASK_CHECK(n > 100 && n < sizeof(stream));
    TASK_CHECK(h264bsdInit(&dec, HANTRO_FALSE) == HANTRO_OK);

    /* drain helper body inline: collect output pictures */
    #define DC_DRAIN() do { \
        u32 _id, _idr, _errs; u8 *_p; \
        while ((_p = h264bsdNextOutputPicture(&dec, &_id, &_idr, &_errs))) { \
            unsigned _W = h264bsdPicWidth(&dec) * 16u; \
            unsigned _H = h264bsdPicHeight(&dec) * 16u; \
            size_t _len = (size_t)_W * _H * 3u / 2u; \
            TASK_CHECK(_errs == 0); \
            TASK_CHECK(pic_n < 4); \
            pic_raw[pic_n] = _p; \
            pic_copy[pic_n] = (uint8_t *)malloc(_len); \
            TASK_CHECK(pic_copy[pic_n] != NULL); \
            memcpy(pic_copy[pic_n], _p, _len); \
            ++pic_n; \
        } \
    } while (0)

    while (off < n) {
        u32 used = 0, r;
        TASK_CHECK(steps < 200);
        r = h264bsdDecode(&dec, stream + off, (u32)(n - off), 0, &used);
        if (r == H264BSD_ERROR || r == H264BSD_PARAM_SET_ERROR ||
            r == H264BSD_MEMALLOC_ERROR) {
            fprintf(stderr, "e2e decode fatal r=%u at off=%zu\n", r, off);
            rc = 1; goto out;
        }
        off += used;
        ++steps;
        DC_DRAIN();
    }
    h264bsdFlushBuffer(&dec);
    DC_DRAIN();

    TASK_CHECK(pic_n == 2);
    TASK_CHECK(h264bsdPicWidth(&dec) == 3);
    TASK_CHECK(h264bsdPicHeight(&dec) == 2);

    /* Persistent decoded grid checks for the P picture (the last decoded
     * picture): mb0..2 are the P-slice I_PCM row (type 31, qpY 0),
     * mb3..5 are P_L0_16x16 at QP 48 with zero MVs and a common ref
     * address equal to the IDR output buffer. */
    TASK_CHECK(dec.mb[0].mbType == I_PCM);
    TASK_CHECK(dec.mb[1].mbType == I_PCM);
    TASK_CHECK(dec.mb[2].mbType == I_PCM);
    TASK_CHECK(dec.mb[3].mbType == P_L0_16x16);
    TASK_CHECK(dec.mb[4].mbType == P_L0_16x16);
    TASK_CHECK(dec.mb[5].mbType == P_L0_16x16);
    TASK_CHECK(dec.mb[3].qpY == 48 && dec.mb[4].qpY == 48 && dec.mb[5].qpY == 48);
    TASK_CHECK(dec.mb[0].qpY == 0);
    TASK_CHECK(dec.mb[3].mv[0].hor == 0 && dec.mb[3].mv[0].ver == 0);
    TASK_CHECK(dec.mb[5].mv[15].hor == 0 && dec.mb[5].mv[15].ver == 0);
    TASK_CHECK(dec.mb[3].refAddr[0] == dec.mb[4].refAddr[0] &&
               dec.mb[4].refAddr[0] == dec.mb[5].refAddr[0]);
    TASK_CHECK(pic_raw[0] != NULL && dec.mb[3].refAddr[0] == pic_raw[0]);
    TASK_CHECK(dec.mb[3].disableDeblockingFilterIdc == 0);

    /* ---- independent reference for the IDR picture ---- */
    {
        db_grid_t rg;
        uint8_t *buf = (uint8_t *)malloc(db_packed_size(3, 2));
        db_grid_attach(&rg, 3, 2, buf);
        unsigned pl, x, y;
        for (unsigned my = 0; my < 2; ++my)
            for (unsigned mx = 0; mx < 3; ++mx)
                dc_mb_set(&rg.mb[my * 3 + mx], 1, 0, DB_INTRA, 0, 0, 0, 0);
        for (pl = 0; pl < 3; ++pl) {
            unsigned w = pl ? 24u : 48u, h = pl ? 16u : 32u;
            for (y = 0; y < h; ++y)
                for (x = 0; x < w; ++x)
                    dc_put(&rg, pl, x, y, dc_e2e_tex(pl, x, y));
        }
        db_deblock_grid(&rg);
        db_diff_t d;
        /* compare against captured IDR output with a proper view */
        db_grid_t av;
        db_grid_attach(&av, 3, 2, pic_copy[0]);
        unsigned nd = db_compare(&rg, &av, &d);
        if (nd) printf("E2E_IDR FIRST_DIFF plane=%u x=%u y=%u ref=%u out=%u n=%u\n",
                       d.plane, d.x, d.y, d.expected, d.actual, nd);
        TASK_CHECK(nd == 0);
        free(buf);
    }

    /* ---- independent reference for the P picture ----
     * Pre-deblock content: top MB row = the authored P-slice PCM bytes
     * (dc_e2e_tex); bottom MB row = zero-MV copies of the IDR picture at
     * the same coordinates (the decoder's inter prediction source is the
     * IDR DPB buffer, which pic_raw[0] points at and pic_copy[0] mirrors). */
    {
        db_grid_t rg;
        uint8_t *buf = (uint8_t *)malloc(db_packed_size(3, 2));
        db_grid_attach(&rg, 3, 2, buf);
        unsigned pl, x, y, changed = 0;
        db_diff_t d;

        /* runtime slice ids: IDR reset the slice counter; P slice A is 1,
         * P slice B is 2 (ResetStorage clears mb.sliceId only after the
         * filter ran).  idc=0 so the cross-slice edge is filtered. */
        dc_mb_set(&rg.mb[0], 1, 0, DB_INTRA, 0, 0, 0, 0);
        dc_mb_set(&rg.mb[1], 1, 0, DB_INTRA, 0, 0, 0, 0);
        dc_mb_set(&rg.mb[2], 1, 0, DB_INTRA, 0, 0, 0, 0);
        dc_mb_set(&rg.mb[3], 2, 0, DB_P16X16, 48, 0, 0, 0);
        dc_mb_set(&rg.mb[4], 2, 0, DB_P16X16, 48, 0, 0, 0);
        dc_mb_set(&rg.mb[5], 2, 0, DB_P16X16, 48, 0, 0, 0);

        for (pl = 0; pl < 3; ++pl) {
            unsigned w = pl ? 24u : 48u, h = pl ? 16u : 32u;
            const uint8_t *idr_plane =
                pl == 0 ? pic_copy[0] :
                pl == 1 ? pic_copy[0] + 48u * 32u :
                          pic_copy[0] + 48u * 32u + 24u * 16u;
            for (y = 0; y < h; ++y)
                for (x = 0; x < w; ++x) {
                    unsigned v;
                    unsigned mb_row = y / (pl ? 8u : 16u);
                    if (mb_row == 0)
                        v = dc_e2e_tex(pl, x, y);          /* P-slice A PCM */
                    else
                        v = idr_plane[(size_t)y * (pl ? 24u : 48u) + x];
                    dc_put(&rg, pl, x, y, v);
                }
        }
        /* count bytes the reference filter will move vs the assembled pre */
        {
            uint8_t *pre = (uint8_t *)malloc(db_packed_size(3, 2));
            memcpy(pre, buf, db_packed_size(3, 2));
            db_deblock_grid(&rg);
            for (size_t k = 0; k < db_packed_size(3, 2); ++k)
                if (buf[k] != pre[k]) ++changed;
            free(pre);
        }
        printf("E2E_P deblock_changed_bytes=%u\n", changed);
        TASK_CHECK(changed > 64);   /* the cross-slice strong edge must fire */

        db_grid_t av;
        db_grid_attach(&av, 3, 2, pic_copy[1]);
        unsigned nd = db_compare(&rg, &av, &d);
        if (nd) printf("E2E_P FIRST_DIFF plane=%u x=%u y=%u ref=%u out=%u n=%u\n",
                       d.plane, d.x, d.y, d.expected, d.actual, nd);
        TASK_CHECK(nd == 0);
        free(buf);
    }

    rc = 0;
out:
    for (unsigned i = 0; i < pic_n; ++i) free(pic_copy[i]);
    h264bsdShutdown(&dec);
    return rc ? 1 : 0;
}

/* ====================================================================== */
/* 7. Registered case table (consumed by task_support/driver.c)           */
/* ====================================================================== */

const struct task_case task_cases[] = {
    { "strength", "intra_cross_and_inner",        case_strength_intra_grid },
    { "strength", "partition_quick_branches",      case_strength_partitions },
    { "strength", "outer_ref_mv_residual_rules",   case_strength_outer_identity },
    { "strength", "slice_idc_gating",              case_strength_slice_gate },

    { "threshold", "luma_qp_offsets_tc_clip",       case_threshold_luma_tc },
    { "threshold", "chroma_map_per_side_average",  case_threshold_chroma_map },
    { "threshold", "chroma_map_top_edge_gate",     case_threshold_chroma_top_gate },
    { "threshold", "strong_edge_neighbor_updates",  case_threshold_strong_neighbors },

    { "order", "luma_band_vertical_then_horizontal", case_order_band_readafterwrite },
    { "order", "cross_mb_raster_sentinels",         case_order_crossmb_sentinels },
    { "order", "public_decode_i_p_multi_slice",     case_e2e_decode_mixed_slices },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
