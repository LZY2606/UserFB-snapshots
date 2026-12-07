/*
 * deblock_contract.c - independent whole-picture numeric regression for the
 * portable C deblocking path of h264bsd.
 *
 * The cases drive the REAL production entry point h264bsdFilterPicture()
 * with real image_t / mbStorage_t grids (and one case drives
 * h264bsdDecode() -> h264bsdNextOutputPicture() through a hand-built
 * Annex-B stream). Boundary strengths are NEVER fed to the internal filter
 * functions: the test only arranges the grid attributes (QP, slice ids,
 * disableDeblockingFilterIdc, per-4x4 residual counts, reference storage
 * identity and quarter-pel motion vectors) and compares every output byte
 * against the independent coordinate reference in deblock_ref.c.
 *
 * The macroblock-internal decoding block numbering differs from natural
 * raster coordinates (the production storage order is the H.264 4x4 block
 * coding order). That translation lives ONLY in the input adapter below
 * (NAT2STORE); the reference speaks natural (bx,by) coordinates exclusively.
 *
 * Registered with the task_support driver via task_cases/task_case_count;
 * this file intentionally defines no main().
 */
#include "check.h"
#include "deblock_ref.h"

#include "h264bsd_deblocking.h"
#include "h264bsd_decoder.h"
#include "h264bsd_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ======================================================================= */
/* Input adapter: natural 4x4 coordinate k = by*4+bx -> production storage  */
/* block index. This is the H.264 luma 4x4 block coding order; it is the   */
/* only place the two numberings meet. The reference never sees this table. */
/* ======================================================================= */
static const unsigned DC_NAT2STORE[16] = {
    0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15
};
/* Self-inverse permutation: storage group q (refAddr[q]) covers storage
 * indices 4q..4q+3, i.e. one natural 8x8 region. */
static const unsigned DC_STORE2NAT[16] = {
    0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15
};

/* Distinct, real reference storages. refPic[] numbers are set equal on every
 * MB on purpose: pointer identity (refAddr) is what the strength rule uses
 * and equal refPic numbers must not be mistaken for the same picture. */
static uint8_t dc_ref_storage[16][64];

#define DC_GUARD_BYTES 128

typedef struct {
    uint8_t *slab;            /* production image slab with sentinels */
    uint8_t *prod_y;
    uint8_t *prod_cb;
    uint8_t *prod_cr;
    mbStorage_t *mbs;
    dc_grid_t ref;            /* independent reference working grid */
} dc_out_t;

static void dc_out_free(dc_out_t *o) {
    if (!o) return;
    free(o->slab);
    free(o->mbs);
    dc_grid_free_planes(&o->ref);
    memset(o, 0, sizeof(*o));
}

/* Build the production grid from a coordinate scene, run the library filter
 * and the independent reference, and compare all three planes plus the
 * outer sentinels. Returns 0 only when every byte matches and guards hold. */
static int dc_run_scene(dc_grid_t *s, dc_out_t *o) {
    int mw = s->mw, mh = s->mh;
    size_t yb = (size_t)mw * mh * 256;
    size_t cb = (size_t)mw * mh * 64;
    size_t slab_size = DC_GUARD_BYTES * 2 + yb + cb * 2;
    int my, mx, i;
    unsigned bad;

    memset(o, 0, sizeof(*o));
    o->slab = (uint8_t *)malloc(slab_size);
    o->mbs = (mbStorage_t *)calloc((size_t)mw * mh, sizeof(mbStorage_t));
    if (!o->slab || !o->mbs) { printf("DC alloc failed\n"); return 2; }

    memset(o->slab, 0xA5, DC_GUARD_BYTES);
    memset(o->slab + slab_size - DC_GUARD_BYTES, 0x5A, DC_GUARD_BYTES);
    o->prod_y = o->slab + DC_GUARD_BYTES;
    o->prod_cb = o->prod_y + yb;
    o->prod_cr = o->prod_cb + cb;
    memcpy(o->prod_y, s->y, yb);
    memcpy(o->prod_cb, s->cb, cb);
    memcpy(o->prod_cr, s->cr, cb);

    /* Adapt coordinate attributes into the production mbStorage layout. */
    for (my = 0; my < mh; ++my) {
        for (mx = 0; mx < mw; ++mx) {
            const dc_mb_t *dm = &s->mb[my][mx];
            mbStorage_t *pm = &o->mbs[my * mw + mx];
            int k, q;
            pm->mbType = (mbType_e)dm->kind;
            pm->sliceId = (u32)dm->slice_id;
            pm->disableDeblockingFilterIdc = (u32)dm->idc;
            pm->filterOffsetA = dm->off_a;
            pm->filterOffsetB = dm->off_b;
            pm->qpY = (u32)dm->qp_y;
            pm->chromaQpIndexOffset = dm->chroma_offset;
            for (k = 0; k < 16; ++k) {
                unsigned st = DC_NAT2STORE[k];
                pm->totalCoeff[st] = dm->coeff[k] ? 1 : 0;
                pm->mv[st].hor = (i16)dm->mv_h[k];
                pm->mv[st].ver = (i16)dm->mv_v[k];
            }
            for (q = 0; q < 4; ++q) {
                unsigned nk = DC_STORE2NAT[4 * q];
                int rid = dm->ref_id[nk];
                pm->refAddr[q] = dc_ref_storage[(unsigned)rid & 15u];
                pm->refPic[q] = 42u; /* same numeric ref id everywhere */
            }
        }
    }
    for (my = 0; my < mh; ++my) {
        for (mx = 0; mx < mw; ++mx) {
            i = my * mw + mx;
            o->mbs[i].mbA = (mx > 0) ? &o->mbs[i - 1] : NULL;
            o->mbs[i].mbB = (my > 0) ? &o->mbs[i - mw] : NULL;
            o->mbs[i].mbC = NULL;
            o->mbs[i].mbD = NULL;
        }
    }

    {
        image_t img;
        memset(&img, 0, sizeof(img));
        img.data = o->prod_y;
        img.width = (u32)mw;
        img.height = (u32)mh;
        h264bsdFilterPicture(&img, o->mbs);
    }

    /* Independent reference on its own mutable copy of the initial grid. */
    dc_grid_init(&o->ref, mw, mh);
    if (dc_grid_alloc_planes(&o->ref) != 0) { printf("DC ref alloc failed\n"); return 2; }
    memcpy(o->ref.y, s->y, yb);
    memcpy(o->ref.cb, s->cb, cb);
    memcpy(o->ref.cr, s->cr, cb);
    memcpy(o->ref.mb, s->mb, sizeof(o->ref.mb));
    dc_reference_filter(&o->ref);

    /* Whole-plane byte comparison with first-difference reporting. */
    {
        struct { const char *name; uint8_t *got; uint8_t *exp; int st, ht; } planes[3] = {
            {"Y",  o->prod_y,  o->ref.y,  mw * 16, mh * 16},
            {"Cb", o->prod_cb, o->ref.cb, mw * 8,  mh * 8},
            {"Cr", o->prod_cr, o->ref.cr, mw * 8,  mh * 8}
        };
        int p, rc = 0;
        for (p = 0; p < 3; ++p) {
            int x, y; unsigned va, vb;
            unsigned nd = 0;
            for (y = 0; y < planes[p].ht; ++y)
                for (x = 0; x < planes[p].st; ++x)
                    if (planes[p].got[(size_t)y * planes[p].st + x] !=
                        planes[p].exp[(size_t)y * planes[p].st + x])
                        ++nd;
            if (dc_first_diff(planes[p].got, planes[p].exp, planes[p].st,
                              planes[p].ht, &x, &y, &va, &vb)) {
                printf("DEB_DIFF plane=%s first=(x=%d,y=%d) library=%u reference=%u "
                       "total_diff_bytes=%u\n", planes[p].name, x, y, va, vb, nd);
                rc = 1;
            } else {
                printf("DEB_PLANE_OK %s bytes=%zu\n", planes[p].name,
                       (size_t)planes[p].st * planes[p].ht);
            }
        }
        bad = 0;
        for (i = 0; i < DC_GUARD_BYTES; ++i) {
            if (o->slab[i] != 0xA5) ++bad;
            if (o->slab[slab_size - DC_GUARD_BYTES + i] != 0x5A) ++bad;
        }
        if (bad) { printf("DEB_GUARD_CORRUPT bad_bytes=%u\n", bad); rc = 1; }
        return rc;
    }
}

/* ----------------------------------------------------------------------- */
/* Pixel / region helpers                                                    */
/* ----------------------------------------------------------------------- */
#define DC_PX(p, st, x, y) ((p)[(size_t)((y) * (st) + (x))])

static unsigned dc_region_changed(const uint8_t *out, const uint8_t *orig,
                                 int stride, int x0, int y0, int w, int h) {
    unsigned n = 0;
    int y, x;
    for (y = y0; y < y0 + h; ++y)
        for (x = x0; x < x0 + w; ++x)
            if (DC_PX(out, stride, x, y) != DC_PX(orig, stride, x, y)) ++n;
    return n;
}

static dc_grid_t *dc_scene_new(int mw, int mh, int fill) {
    dc_grid_t *g = (dc_grid_t *)calloc(1, sizeof(*g));
    if (!g) return NULL;
    dc_grid_init(g, mw, mh);
    if (dc_grid_alloc_planes(g) != 0) { free(g); return NULL; }
    memset(g->y, fill, g->y_bytes);
    memset(g->cb, fill, g->c_bytes);
    memset(g->cr, fill, g->c_bytes);
    return g;
}

static void dc_scene_free(dc_grid_t *g) {
    if (!g) return;
    dc_grid_free_planes(g);
    free(g);
}

/* Paint a vertical edge profile at boundary column E over n rows.
 * Values are p2(E-3),p1(E-2),p0(E-1),q0(E),q1(E+1),q2(E+2). */
static void dc_paint_v(uint8_t *p, int st, int E, int y0, int n,
                       int p2, int p1, int p0, int q0, int q1, int q2) {
    int r;
    for (r = 0; r < n; ++r) {
        int y = y0 + r;
        DC_PX(p, st, E - 3, y) = (uint8_t)p2;
        DC_PX(p, st, E - 2, y) = (uint8_t)p1;
        DC_PX(p, st, E - 1, y) = (uint8_t)p0;
        DC_PX(p, st, E,     y) = (uint8_t)q0;
        DC_PX(p, st, E + 1, y) = (uint8_t)q1;
        DC_PX(p, st, E + 2, y) = (uint8_t)q2;
    }
}

/* Paint a horizontal edge profile at boundary row Y over n columns. */
static void dc_paint_h(uint8_t *p, int st, int Y, int x0, int n,
                       int p2, int p1, int p0, int q0, int q1, int q2) {
    int c;
    for (c = 0; c < n; ++c) {
        int x = x0 + c;
        DC_PX(p, st, x, Y - 3) = (uint8_t)p2;
        DC_PX(p, st, x, Y - 2) = (uint8_t)p1;
        DC_PX(p, st, x, Y - 1) = (uint8_t)p0;
        DC_PX(p, st, x, Y)     = (uint8_t)q0;
        DC_PX(p, st, x, Y + 1) = (uint8_t)q1;
        DC_PX(p, st, x, Y + 2) = (uint8_t)q2;
    }
}

/* A gentle low-contrast field so gate tests pass on most edges while the
 * explicitly painted profiles still carry the targeted numeric cases. */
static void dc_gentle_field(uint8_t *py, uint8_t *pcb, uint8_t *pcr,
                            int mw, int mh, unsigned seed) {
    int LW = mw * 16, CW = mw * 8;
    int x, yy;
    for (yy = 0; yy < mh * 16; ++yy)
        for (x = 0; x < LW; ++x)
            DC_PX(py, LW, x, yy) = (uint8_t)(128 + (((x * 7 + yy * 13 + seed) % 13)) - 6);
    for (yy = 0; yy < mh * 8; ++yy)
        for (x = 0; x < CW; ++x) {
            int v = 128 + (((x * 5 + yy * 11 + seed) % 11)) - 5;
            DC_PX(pcb, CW, x, yy) = (uint8_t)v;
            DC_PX(pcr, CW, x, yy) = (uint8_t)(v + 1);
        }
}

/* ======================================================================= */
/* GROUP strength                                                          */
/* ======================================================================= */

/* S1: all four partition shortcuts (16x16, 16x8, 8x16, 8x8) plus intra
 * neighbours, wired through the real mbStorage grid. The coordinate
 * reference derives the same edge strengths from natural 4x4 attributes. */
static int case_strength_partition_branches(void) {
    dc_grid_t *s = dc_scene_new(4, 2, 128);
    dc_out_t o;
    int my, mx, k;
    int rc = 0;

    dc_gentle_field(s->y, s->cb, s->cr, 4, 2, 3);
    for (my = 0; my < 2; ++my) {
        for (mx = 0; mx < 4; ++mx) {
            dc_mb_t *m = &s->mb[my][mx];
            m->slice_id = 0;
            m->idc = 0;
            m->qp_y = 26;
            m->chroma_offset = 0;
            m->off_a = 0;
            m->off_b = 0;
            m->kind = DC_MB_P16X16;
            for (k = 0; k < 16; ++k) {
                m->coeff[k] = ((k + mx + my) % 5 == 0) ? 1 : 0;
                m->ref_id[k] = (mx + my) & 3;
                m->mv_h[k] = 0;
                m->mv_v[k] = 0;
            }
        }
    }
    /* Column 1 = 16x8: the middle horizontal edge (y=8) separates the two
     * 16x8 partitions with MV difference 8 quarter-pel units -> bs 1. */
    s->mb[0][1].kind = DC_MB_P16X8;
    for (k = 0; k < 16; ++k) {
        int by = k / 4;
        s->mb[0][1].ref_id[k] = (by < 2) ? 0 : 1;
        s->mb[0][1].mv_h[k]   = (by < 2) ? 0 : 8;
    }
    /* Column 2 = 8x16: the middle vertical edge (x=8 local) separates the
     * two 8x16 partitions with MV difference -8 -> bs 1. */
    s->mb[0][2].kind = DC_MB_P8X16;
    for (k = 0; k < 16; ++k) {
        int bx = k % 4;
        s->mb[0][2].ref_id[k] = (bx < 2) ? 0 : 2;
        s->mb[0][2].mv_h[k]   = (bx < 2) ? 0 : -8;
    }
    /* Column 3 = 8x8: four 8x8 regions with distinct refs / MVs / coeff. */
    s->mb[0][3].kind = DC_MB_P8X8;
    for (k = 0; k < 16; ++k) {
        int q = (k / 8) * 2 + (k % 4) / 2;
        s->mb[0][3].ref_id[k] = q;
        s->mb[0][3].mv_h[k] = (q * 3) % 7 - 3;
        s->mb[0][3].mv_v[k] = (q * 5) % 7 - 3;
    }
    /* Bottom row: intra MBs at columns 0 and 3 -> outer edges reach bs 4. */
    s->mb[1][0].kind = DC_MB_INTRA;
    s->mb[1][3].kind = DC_MB_INTRA;
    for (k = 0; k < 16; ++k) {
        s->mb[1][0].coeff[k] = 0; s->mb[1][0].ref_id[k] = 0;
        s->mb[1][0].mv_h[k] = 0;  s->mb[1][0].mv_v[k] = 0;
        s->mb[1][3].coeff[k] = 0; s->mb[1][3].ref_id[k] = 0;
        s->mb[1][3].mv_h[k] = 0;  s->mb[1][3].mv_v[k] = 0;
    }

    /* Explicit gate-passing profiles on the branch-signature edges. */
    /* 16x8 middle horizontal edge at global Y=8, x=16..31. */
    dc_paint_h(s->y, 64, 8, 16, 16, 118, 120, 122, 128, 130, 132);
    /* 8x16 middle vertical edge at global E=40 (MB col2 origin x=32 + 8). */
    dc_paint_v(s->y, 64, 40, 0, 16, 120, 121, 123, 129, 130, 131);
    /* 8x8 central cross of MB col3 (origin x=48): E=56 and Y=8. */
    dc_paint_v(s->y, 64, 56, 0, 16, 119, 121, 123, 128, 130, 132);
    dc_paint_h(s->y, 64, 8, 48, 16, 119, 121, 123, 128, 130, 132);
    /* Intra top edge of bottom-left MB at Y=16, x=0..15 (strong bs4). */
    dc_paint_h(s->y, 64, 16, 0, 16, 120, 121, 122, 125, 126, 127);
    /* Chroma profiles on the same signature edges. */
    dc_paint_h(s->cb, 32, 4, 8, 8, 120, 122, 124, 130, 128, 126);
    dc_paint_v(s->cb, 32, 20, 0, 8, 120, 122, 124, 130, 128, 126);

    TASK_CHECK(dc_run_scene(s, &o) == 0);

    /* The selected strengths must have observable effect: each signature
     * edge region contains pixels changed by the library filter. */
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 64, 16, 6, 16, 6) >= 1);
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 64, 37, 0, 6, 16) >= 1);
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 64, 53, 0, 6, 16) >= 1);
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 64, 0, 13, 16, 6) >= 1);
    TASK_CHECK(dc_region_changed(o.prod_cb, s->cb, 32, 8, 2, 8, 4) >= 1);

    dc_out_free(&o);
    dc_scene_free(s);
    return rc;
}

/* S2: the full boundary-strength decision matrix on a single isolated
 * cross-MB edge (x=16 in a 2x1 grid). Each sub-scene configures one
 * decision with partition-consistent attributes (a 16x16 partition has
 * one ref/MV for all its 4x4 blocks), paints a gate-passing profile, runs
 * the real filter + independent reference, and checks the observable pixel
 * effect. Decisions: intra->4 (owner / neighbour), residual on owner or
 * neighbour->2, distinct ref storage with equal refPic->1, MV component
 * difference exactly 4 quarter-pel->1, difference 3->0, identical->0. */
static int case_strength_decision_matrix(void) {
    enum { DC_D_INTRA_OWNER = 0, DC_D_INTRA_NEIGH, DC_D_RES_OWNER,
           DC_D_RES_NEIGH, DC_D_REF_ID, DC_D_MV_EQ4, DC_D_MV_LT4,
           DC_D_IDENTICAL, DC_D_COUNT };
    unsigned d;
    unsigned active[DC_D_COUNT] = {1, 1, 1, 1, 1, 1, 0, 0};

    for (d = 0; d < DC_D_COUNT; ++d) {
        dc_grid_t *s = dc_scene_new(2, 1, 128); /* 32x16 Y, 16x8 chroma */
        dc_out_t o;
        dc_mb_t *L = &s->mb[0][0]; /* left MB  (x 0..15) */
        dc_mb_t *R = &s->mb[0][1]; /* right MB (x16..31), owns edge x=16 */
        unsigned changed_y, changed_c;

        L->kind = DC_MB_P16X16; L->qp_y = 26; L->idc = 0; L->slice_id = 0;
        R->kind = DC_MB_P16X16; R->qp_y = 26; R->idc = 0; R->slice_id = 0;

        /* Gate-passing profile across E=16 over all 16 luma rows. */
        dc_paint_v(s->y, 32, 16, 0, 16, 120, 122, 124, 130, 128, 126);

        switch (d) {
        case DC_D_INTRA_OWNER:
            R->kind = DC_MB_INTRA;
            break;
        case DC_D_INTRA_NEIGH:
            L->kind = DC_MB_INTRA;
            break;
        case DC_D_RES_OWNER:
            for (int k = 0; k < 4; ++k) R->coeff[k * 4 + 0] = 1; /* R left col */
            break;
        case DC_D_RES_NEIGH:
            for (int k = 0; k < 4; ++k) L->coeff[k * 4 + 3] = 1; /* L right col */
            break;
        case DC_D_REF_ID:
            for (int k = 0; k < 16; ++k) { L->ref_id[k] = 0; R->ref_id[k] = 1; }
            break;
        case DC_D_MV_EQ4:
            for (int k = 0; k < 16; ++k) R->mv_h[k] = 4; /* diff exactly 4 */
            break;
        case DC_D_MV_LT4:
            for (int k = 0; k < 16; ++k) R->mv_h[k] = 3; /* diff 3 < threshold */
            break;
        case DC_D_IDENTICAL:
            break;
        }

        TASK_CHECK(dc_run_scene(s, &o) == 0);

        changed_y = dc_region_changed(o.prod_y, s->y, 32, 0, 0, 32, 16);
        changed_c = dc_region_changed(o.prod_cb, s->cb, 16, 0, 0, 16, 8)
                  + dc_region_changed(o.prod_cr, s->cr, 16, 0, 0, 16, 8);
        if (active[d]) {
            TASK_CHECK(changed_y >= 1);
        } else {
            /* bs=0: no edge call anywhere in this minimal grid -> the
             * painted picture (and chroma) must be byte-identical. */
            TASK_CHECK(changed_y == 0);
            TASK_CHECK(changed_c == 0);
        }

        if (d == DC_D_REF_ID) {
            /* The reference identity is real distinct storage even though
             * refPic numbers are all 42. The b=0 edge pair touches
             * R.refAddr[0] and L.refAddr[1] (storage groups of the two
             * 8x8 regions adjacent to the top segment). */
            TASK_CHECK(o.mbs[1].refAddr[0] == dc_ref_storage[1]);
            TASK_CHECK(o.mbs[0].refAddr[1] == dc_ref_storage[0]);
            TASK_CHECK(o.mbs[1].refAddr[0] != o.mbs[0].refAddr[1]);
            TASK_CHECK(o.mbs[1].refPic[0] == 42);
            TASK_CHECK(o.mbs[0].refPic[1] == 42);
        }

        dc_out_free(&o);
        dc_scene_free(s);
    }
    return 0;
}

/* S3: sliceId + disableDeblockingFilterIdc jointly decide outer-edge
 * read/write. idc=2 across slices suppresses the cross-slice outer edge but
 * inner edges still filter; idc=1 disables the whole MB. Sentinels are
 * checked by dc_run_scene; disabled-edge neighbourhoods must be preserved. */
static int case_strength_slice_idc_ownership(void) {
    dc_grid_t *s = dc_scene_new(4, 2, 128);
    dc_out_t o;
    int k;

    for (int my = 0; my < 2; ++my)
        for (int mx = 0; mx < 4; ++mx) {
            dc_mb_t *m = &s->mb[my][mx];
            m->kind = DC_MB_P16X16; m->qp_y = 26; m->idc = 0;
            m->slice_id = (mx < 2) ? 0u : 1u;   /* vertical slice split at x=32 */
        }
    /* Owner of the boundary edge x=32 in the top row: MB(2,0), idc=2. */
    s->mb[0][2].idc = 2;
    /* Owner of the same boundary in the bottom row: MB(2,1), idc=0. */
    s->mb[1][2].idc = 0;
    /* MB(3,1): idc=1 -> nothing at all filtered, even with residual/MV. */
    s->mb[1][3].idc = 1;
    s->mb[1][3].coeff[0] = 1;
    s->mb[1][3].mv_h[0] = 10;
    /* Give the boundary edges residual strength so they would filter if
     * the flags allowed it. */
    for (k = 0; k < 4; ++k) {
        s->mb[0][2].coeff[k * 4 + 0] = 1;   /* MB(2,0) left column */
        s->mb[1][2].coeff[k * 4 + 0] = 1;   /* MB(2,1) left column */
    }
    /* MB(2,0) inner edge residual (local x=4, band rows) so its INNER
     * filtering is provably still alive under idc=2. */
    s->mb[0][2].coeff[1] = 1;
    s->mb[0][2].coeff[2] = 1;

    /* Strong profile on the suppressed cross-slice edge x=32 (top row). */
    dc_paint_v(s->y, 64, 32, 0, 16, 90, 90, 90, 180, 180, 180);
    /* Gate-passing profile on the enabled cross-slice edge x=32 (bottom). */
    dc_paint_v(s->y, 64, 32, 16, 16, 120, 121, 123, 129, 130, 131);
    /* Profile on MB(2,0)'s inner vertical edge E=36 (origin x=32 + 4). */
    dc_paint_v(s->y, 64, 36, 0, 4, 120, 121, 123, 129, 130, 131);
    /* Profile inside the idc=1 MB(3,1) (origin x=48,y=16). */
    dc_paint_v(s->y, 64, 52, 16, 16, 90, 90, 90, 180, 180, 180);

    TASK_CHECK(dc_run_scene(s, &o) == 0);

    /* idc=2 + cross-slice: the suppressed x=32 outer edge must not write
     * its core p0 column x=31 (no other active edge reaches that column:
     * MB(1,0) is coefficient-free and MB(2,0)'s nearest inner edge starts
     * at E=36). The band-0 q0 pixel (32,0) is likewise untouched because the
     * band-0 horizontal edge is the picture-top outer edge (disabled). */
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 64, 31, 0, 1, 16) == 0);
    TASK_CHECK(DC_PX(o.prod_y, 64, 32, 0) == DC_PX(s->y, 64, 32, 0));
    /* ...but the same MB's inner edge still filtered. */
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 64, 33, 0, 6, 4) >= 1);
    /* idc=0 owner across the slice boundary: edge filtered. */
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 64, 31, 16, 2, 16) >= 1);
    /* idc=1 MB: every byte of the MB stays as input. */
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 64, 48, 16, 16, 16) == 0);
    TASK_CHECK(dc_region_changed(o.prod_cb, s->cb, 32, 24, 8, 8, 8) == 0);

    dc_out_free(&o);
    dc_scene_free(s);
    return 0;
}

/* ======================================================================= */
/* GROUP threshold                                                         */
/* ======================================================================= */

/* T1: adjacent MB QPs differ and cross the chroma non-linear mapping;
 * positive/negative chromaQpIndexOffset and independent filterOffsetA/B.
 * The decisive chroma outer-edge arithmetic is: map each side's (QP_Y +
 * chroma offset) through QP_C separately, then round-average. The two
 * sensitive edges below give correct index 30 (alpha 25 / beta 8) while the
 * "average luma QP first, then map" degradation yields index 29
 * (alpha 22 / beta 7) and leaves the boundary pixels unfiltered. */
static int case_threshold_chroma_qp_mapping(void) {
    dc_grid_t *s = dc_scene_new(3, 2, 128);
    dc_out_t o;
    dc_thr_t t;
    int k;

    for (int my = 0; my < 2; ++my)
        for (int mx = 0; mx < 3; ++mx) {
            dc_mb_t *m = &s->mb[my][mx];
            m->kind = DC_MB_P16X16; m->idc = 0; m->slice_id = my;
            m->qp_y = 26; m->chroma_offset = 0; m->off_a = 0; m->off_b = 0;
        }
    /* Top row vertical sensitive LEFT edge E=x8 owned by B=(1,0):
     * owner qp28/co0/off0 vs neighbour A=(0,0) qp32. */
    s->mb[0][0].qp_y = 32;
    s->mb[0][1].qp_y = 28;
    /* E=x16 owned by C=(2,0): qp26, chroma offset +2, offA +2, offB -4,
     * neighbour B qp28 (trace coverage for positive offset). */
    s->mb[0][2].qp_y = 26;
    s->mb[0][2].chroma_offset = 2;
    s->mb[0][2].off_a = 2;
    s->mb[0][2].off_b = -4;
    for (k = 0; k < 4; ++k) {
        s->mb[0][1].coeff[k * 4 + 0] = 1;
        s->mb[0][2].coeff[k * 4 + 0] = 1;
    }
    /* Bottom row horizontal sensitive TOP edge Y=8(chroma)/Y=16(luma) under
     * D=(0,1): owner qp28 vs A qp32 -> same 30-vs-29 mapping discrepancy. */
    s->mb[1][0].qp_y = 28;
    for (k = 0; k < 4; ++k) s->mb[1][0].coeff[k] = 1;
    /* E=(1,1): positive chroma offset + independent offsets. */
    s->mb[1][1].qp_y = 26; s->mb[1][1].chroma_offset = 2;
    s->mb[1][1].off_a = 2; s->mb[1][1].off_b = -2;
    for (k = 0; k < 4; ++k) s->mb[1][1].coeff[k] = 1;
    /* F=(2,1): negative chroma offset -3 with independent offsets. */
    s->mb[1][2].qp_y = 31; s->mb[1][2].chroma_offset = -3;
    s->mb[1][2].off_a = -2; s->mb[1][2].off_b = 4;
    for (k = 0; k < 4; ++k) s->mb[1][2].coeff[k] = 1;

    /* Chroma boundary profiles sitting exactly on the alpha=25 (correct)
     * vs alpha=22 (degraded) gate: |p0-q0|=22, beta neighbours small. */
    dc_paint_v(s->cb, 24, 8, 0, 8, 0, 104, 100, 122, 120, 0);
    dc_paint_v(s->cr, 24, 8, 0, 8, 0, 104, 100, 122, 120, 0);
    /* Positive-offset vertical edge E=16 gentle passing profile. */
    dc_paint_v(s->cb, 24, 16, 0, 8, 0, 130, 128, 140, 138, 0);
    dc_paint_v(s->cr, 24, 16, 0, 8, 0, 130, 128, 140, 138, 0);
    /* Sensitive TOP chroma edge at Y=8, x=0..7 (D|A). */
    dc_paint_h(s->cb, 24, 8, 0, 8, 0, 104, 100, 122, 120, 0);
    dc_paint_h(s->cr, 24, 8, 0, 8, 0, 104, 100, 122, 120, 0);
    /* Other top chroma segments gentle. */
    dc_paint_h(s->cb, 24, 8, 8, 8, 0, 128, 126, 134, 132, 0);
    dc_paint_h(s->cr, 24, 8, 8, 8, 0, 128, 126, 134, 132, 0);
    dc_paint_h(s->cb, 24, 8, 16, 8, 0, 120, 124, 130, 128, 0);
    dc_paint_h(s->cr, 24, 8, 16, 8, 0, 120, 124, 130, 128, 0);
    /* Keep luma planes flat so luma threshold arithmetic does not distract;
     * flat luma filters are no-ops numerically. */
    memset(s->y, 128, (size_t)3 * 2 * 256);

    TASK_CHECK(dc_run_scene(s, &o) == 0);

    /* Exact standard-threshold trace for the sensitive LEFT chroma edge:
     * QpC(28)=28, QpC(32)=31, rounded avg = 30 -> alpha[30]=25,
     * beta[30]=8, tc0[30] = {1,1,2}. The degraded average-first path gives
     * QpC((28+32+1)>>1 = 30) = 29 -> alpha[29]=22, beta[29]=7. */
    dc_thr_chroma_outer(&s->mb[0][1], &s->mb[0][0], &t);
    TASK_CHECK(t.index_a == 30);
    TASK_CHECK(t.index_b == 30);
    TASK_CHECK(t.alpha == 25);
    TASK_CHECK(t.beta == 8);
    TASK_CHECK(t.tc[1] == 1);
    TASK_CHECK(t.tc[2] == 2);
    TASK_CHECK(dc_chroma_qp_table[30] == 29);
    TASK_CHECK(dc_chroma_qp_table[32] == 31);
    TASK_CHECK(dc_alpha_table[29] == 22);
    TASK_CHECK(dc_beta_table[29] == 7);

    /* Positive-offset edge trace: owner C qp26 co+2 -> QpC(28)=28;
     * neighbour B qp28 with same offset -> QpC(30)=29; avg=29;
     * indexA = 29 + offA(2) = 31 -> alpha[31]=28;
     * indexB = 29 + offB(-4) = 25 -> beta[25]=4. */
    dc_thr_chroma_outer(&s->mb[0][2], &s->mb[0][1], &t);
    TASK_CHECK(t.index_a == 31);
    TASK_CHECK(t.index_b == 25);
    TASK_CHECK(t.alpha == 28);
    TASK_CHECK(t.beta == 4);

    /* Negative-offset edge trace (F vs C qp26): F qp31 co-3 -> QpC(28)=28;
     * C qp26 co-3 -> QpC(23)=23; avg=(28+23+1)>>1=26;
     * indexA=26-2=24 -> alpha[24]=12; indexB=26+4=30 -> beta[30]=8. */
    dc_thr_chroma_outer(&s->mb[1][2], &s->mb[0][2], &t);
    TASK_CHECK(t.index_a == 24);
    TASK_CHECK(t.index_b == 30);
    TASK_CHECK(t.alpha == 12);
    TASK_CHECK(t.beta == 8);

    /* Concrete pixels of the sensitive E=x8 Cb edge, first row: correct
     * bs=2 chroma tc = tc0[30][1]+1 = 2; delta=+2 -> p0 100->102,
     * q0 122->120. */
    TASK_CHECK(DC_PX(o.prod_cb, 24, 7, 0) == 102);
    TASK_CHECK(DC_PX(o.prod_cb, 24, 8, 0) == 120);
    TASK_CHECK(DC_PX(o.prod_cr, 24, 7, 0) == 102);
    TASK_CHECK(DC_PX(o.prod_cr, 24, 8, 0) == 120);
    /* The TOP sensitive edge first chroma column row Y=8: same update. */
    TASK_CHECK(DC_PX(o.prod_cb, 24, 0, 7) == 102);
    TASK_CHECK(DC_PX(o.prod_cb, 24, 0, 8) == 120);

    dc_out_free(&o);
    dc_scene_free(s);
    return 0;
}

/* T2: gate decisions, normal tc clipping and the bS==4 strong filter's
 * per-side conditions and neighbour updates, with concrete byte checks. */
static int case_threshold_gates_tc_strong(void) {
    /* --- Scene A: normal bs=1 edge with binding tc/tmp clipping ---
     * A single 2x1 grid; the only active edge is the cross-MB x=16 edge
     * (owner R) driven by a uniform MV difference of 4 quarter-pel units
     * (bs=1). Both MBs are coefficient-free P16x16 with equal QP30, so no
     * inner edge and no horizontal edge fires. The profile below makes the
     * core delta candidate (8) exceed the growing clip range (+/-3). */
    {
        dc_grid_t *s = dc_scene_new(2, 1, 128);
        dc_out_t o;
        s->mb[0][0].kind = DC_MB_P16X16; s->mb[0][0].qp_y = 30;
        s->mb[0][1].kind = DC_MB_P16X16; s->mb[0][1].qp_y = 30;
        for (int k = 0; k < 16; ++k) s->mb[0][1].mv_h[k] = 4; /* diff vs L=0 */
        /* E=16 profile, identical on all 16 rows:
         * col13 p2=118, col14 p1=120, col15 p0=122, col16 q0=144,
         * col17 q1=142, col18 q2=140. */
        dc_paint_v(s->y, 32, 16, 0, 16, 118, 120, 122, 144, 142, 140);
        TASK_CHECK(dc_run_scene(s, &o) == 0);
        /* Spec integer arithmetic at QP30 (alpha25 beta8, bs1 -> tc=1):
         * p1 outer val=((118+133-240)>>1)=5 clipped to +/-1 -> col14 121;
         * q1 outer val=((140+133-284)>>1)=-6 clipped to -1 -> col17 141;
         * tmp grows 1->3 (both neighbour updates applied); core val=70>>3=8
         * clipped to +/-3 -> p0 col15 = 122+3 = 125, q0 col16 = 144-3 = 141. */
        TASK_CHECK(DC_PX(o.prod_y, 32, 14, 0) == 121);
        TASK_CHECK(DC_PX(o.prod_y, 32, 15, 0) == 125);
        TASK_CHECK(DC_PX(o.prod_y, 32, 16, 0) == 141);
        TASK_CHECK(DC_PX(o.prod_y, 32, 17, 0) == 141);
        /* The same update repeats on every row of the four 4-row segments. */
        TASK_CHECK(DC_PX(o.prod_y, 32, 15, 7) == 125);
        TASK_CHECK(DC_PX(o.prod_y, 32, 16, 15) == 141);
        dc_out_free(&o);
        dc_scene_free(s);
    }
    /* --- Scene B: alpha gate blocks an edge (|p0-q0| >= alpha) --- */
    {
        dc_grid_t *s = dc_scene_new(2, 1, 128);
        dc_out_t o;
        s->mb[0][0].qp_y = 26;
        s->mb[0][1].kind = DC_MB_INTRA; s->mb[0][1].qp_y = 26;
        /* x=16 owner is intra -> bs4 but the outer gate alpha=15 blocks:
         * |p0-q0|=30. The edge core columns x=15/16 (no inner edge of R
         * reaches that far left) must stay exactly the painted values. */
        dc_paint_v(s->y, 32, 16, 0, 16, 100, 100, 100, 130, 130, 130);
        TASK_CHECK(dc_run_scene(s, &o) == 0);
        TASK_CHECK(dc_region_changed(o.prod_y, s->y, 32, 15, 0, 2, 16) == 0);
        TASK_CHECK(DC_PX(o.prod_y, 32, 15, 0) == 100);
        TASK_CHECK(DC_PX(o.prod_y, 32, 16, 0) == 130);
        dc_out_free(&o);
        dc_scene_free(s);
    }
    /* --- Scene C: strong bs=4, both sides take the 3-tap neighbour path --- */
    {
        dc_grid_t *s = dc_scene_new(2, 1, 128);
        dc_out_t o;
        s->mb[0][0].qp_y = 26;
        s->mb[0][1].kind = DC_MB_INTRA; s->mb[0][1].qp_y = 26;
        /* Gentle ramp across E=16: |p0-q0|=2 < (alpha>>2)+2=5 and all
         * |p2-p0|/|q2-q0| < beta=6 -> both strong 3-tap updates fire.
         * Hand-computed row0 strong outputs (cols 13..16 are never touched
         * by R's later inner E=20 edge, whose writes start at col18):
         * col13 (p2 3-tap) = (2*128+3*120+369+4)>>3 = 123;
         * col14 (p1 3-tap) = (120+369+2)>>2 = 122;
         * col15 (p0 3-tap) = (120+2*369+126+4)>>3 = 123;
         * col16 (q0 3-tap) = (121+2*374+127+4)>>3 = 125. */
        dc_paint_v(s->y, 32, 16, 0, 4, 120, 121, 123, 125, 126, 127);
        TASK_CHECK(dc_run_scene(s, &o) == 0);
        TASK_CHECK(DC_PX(o.prod_y, 32, 13, 0) == 123);
        TASK_CHECK(DC_PX(o.prod_y, 32, 14, 0) == 122);
        TASK_CHECK(DC_PX(o.prod_y, 32, 15, 0) == 123);
        TASK_CHECK(DC_PX(o.prod_y, 32, 16, 0) == 125);
        TASK_CHECK(dc_region_changed(o.prod_y, s->y, 32, 12, 0, 8, 4) >= 6);
        dc_out_free(&o);
        dc_scene_free(s);
    }
    /* --- Scene D: strong bs=4 with tmpFlag false -> 2-tap fallback --- */
    {
        dc_grid_t *s = dc_scene_new(2, 1, 128);
        dc_out_t o;
        s->mb[0][0].qp_y = 26;
        s->mb[0][1].kind = DC_MB_INTRA; s->mb[0][1].qp_y = 26;
        /* |p0-q0|=10 >= (15>>2)+2=5 -> tmpFlag false; gate itself passes
         * (< alpha=15), so the fallback (2p1+p0+q1+2)>>2 updates p0/q0. */
        dc_paint_v(s->y, 32, 16, 0, 4, 120, 120, 120, 130, 130, 130);
        TASK_CHECK(dc_run_scene(s, &o) == 0);
        /* Fallback p0' = (2*120+120+130+2)>>2 = 492>>2 = 123;
         * q0' = (2*130+130+120+2)>>2 = 512>>2 = 128. */
        TASK_CHECK(DC_PX(o.prod_y, 32, 15, 0) == 123);
        TASK_CHECK(DC_PX(o.prod_y, 32, 16, 0) == 128);
        dc_out_free(&o);
        dc_scene_free(s);
    }
    /* --- Scene E: strong bs=4 with only the q-side neighbour condition --- */
    {
        dc_grid_t *s = dc_scene_new(2, 1, 128);
        dc_out_t o;
        s->mb[0][0].qp_y = 26;
        s->mb[0][1].kind = DC_MB_INTRA; s->mb[0][1].qp_y = 26;
        /* tmpFlag true (small p0-q0); p2 far from p0 (p-side 3-tap off,
         * fallback), q2 close to q0 (q-side 3-tap on). */
        dc_paint_v(s->y, 32, 16, 0, 4, 80, 120, 123, 125, 126, 126);
        TASK_CHECK(dc_run_scene(s, &o) == 0);
        TASK_CHECK(dc_region_changed(o.prod_y, s->y, 32, 12, 0, 8, 4) >= 4);
        dc_out_free(&o);
        dc_scene_free(s);
    }
    return 0;
}

/* T3: luma outer QP rounding with independent filterOffsetA/B and clipping
 * at the 0/51 index bounds. Chroma planes stay flat. */
static int case_threshold_luma_qp_offsets_clamp(void) {
    dc_grid_t *s = dc_scene_new(2, 2, 128);
    dc_out_t o;
    dc_thr_t t;

    /* Top row pair for a vertical outer edge E=x=16 owned by B=(1,0):
     * owner qp 50 with offA +6/offB +6 -> inner/avg index clips to 51. */
    s->mb[0][0].qp_y = 40;
    s->mb[0][1].kind = DC_MB_P16X16;
    s->mb[0][1].qp_y = 50; s->mb[0][1].off_a = 6; s->mb[0][1].off_b = 6;
    s->mb[0][1].coeff[0] = 1;
    /* Bottom row horizontal TOP edge Y=16 owned by D=(0,1): owner qp 2 with
     * offA -6/offB -6 vs A=(0,0) qp 40 -> average (2+40+1)>>1=21 then
     * offsets clip the A index low and B index low. */
    s->mb[1][0].qp_y = 2; s->mb[1][0].off_a = -6; s->mb[1][0].off_b = -6;
    s->mb[1][0].coeff[0] = 1;
    s->mb[1][1].qp_y = 26;
    s->mb[1][1].kind = DC_MB_P16X16;
    /* Give the target edges gate-passing profiles (high QP -> wide gates;
     * low-QP clipped edge has alpha/beta 0 and must preserve). */
    dc_paint_v(s->y, 32, 16, 0, 16, 200, 205, 210, 215, 220, 225);
    dc_paint_h(s->y, 32, 16, 0, 16, 100, 105, 110, 115, 120, 125);
    memset(s->cb, 128, (size_t)2 * 2 * 64);
    memset(s->cr, 128, (size_t)2 * 2 * 64);

    TASK_CHECK(dc_run_scene(s, &o) == 0);

    /* High-QP outer edge: qpAv=(50+40+1)>>1=45; indexA=clip(45+6)=51;
     * indexB=51 -> alpha=beta=255/18 (table ends). */
    dc_thr_luma_outer(&s->mb[0][1], &s->mb[0][0], &t);
    TASK_CHECK(t.index_a == 51);
    TASK_CHECK(t.index_b == 51);
    TASK_CHECK(t.alpha == 255);
    TASK_CHECK(t.beta == 18);
    TASK_CHECK(t.tc[2] == 25);

    /* Low-QP outer edge: qpAv=(2+40+1)>>1=21; indexA=clip(21-6)=15 ->
     * alpha[15]=0; indexB=15 -> beta[15]=0: edge cannot filter. */
    dc_thr_luma_outer(&s->mb[1][0], &s->mb[0][0], &t);
    TASK_CHECK(t.index_a == 15);
    TASK_CHECK(t.index_b == 15);
    TASK_CHECK(t.alpha == 0);
    TASK_CHECK(t.beta == 0);
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 32, 0, 13, 16, 6) == 0);

    /* Rounding check on a plain pair: qp 26 vs 27 -> avg (26+27+1)>>1=27. */
    {
        dc_mb_t owner = s->mb[1][1];
        dc_mb_t nb = s->mb[0][1];
        owner.qp_y = 26; owner.off_a = 0; owner.off_b = 0;
        nb.qp_y = 27;
        dc_thr_luma_outer(&owner, &nb, &t);
        TASK_CHECK(t.index_a == 27);
        TASK_CHECK(t.alpha == dc_alpha_table[27]);
    }

    dc_out_free(&o);
    dc_scene_free(s);
    return 0;
}

/* ======================================================================= */
/* GROUP order                                                             */
/* ======================================================================= */

/* O1: crossing-edge texture where the horizontal pass of each 4-row band
 * reads pixels just written by the vertical pass of the same band. The
 * independent reference submits edges in the same ordered in-place sequence
 * as the library; swapping horizontal before vertical (the documented
 * degradation) changes the output at crossing pixels. */
static int case_order_luma_cross_directions(void) {
    dc_grid_t *s = dc_scene_new(2, 2, 128);
    dc_out_t o;
    int x, y;

    /* Low-contrast deterministic field so many gates pass. */
    for (y = 0; y < 32; ++y)
        for (x = 0; x < 32; ++x)
            DC_PX(s->y, 32, x, y) = (uint8_t)(128 + ((x * 3 + y * 2) % 17) - 8);
    /* All intra -> every edge active (inner bs3, cross outer bs4). */
    for (int my = 0; my < 2; ++my)
        for (int mx = 0; mx < 2; ++mx) {
            dc_mb_t *m = &s->mb[my][mx];
            m->kind = DC_MB_INTRA; m->qp_y = 26; m->idc = 0; m->slice_id = 0;
        }
    /* Signature crossing around the inner cross of MB(1,1) at (20,20):
     * vertical edge E=20 rows 16..23 and horizontal edge Y=20 cols16..23. */
    dc_paint_v(s->y, 32, 20, 16, 8, 118, 120, 124, 132, 130, 134);
    dc_paint_h(s->y, 32, 20, 16, 8, 120, 122, 125, 131, 129, 133);
    /* MB(1,1) left outer edge E=16 lower bands crossing Y=20. */
    dc_paint_v(s->y, 32, 16, 20, 4, 117, 119, 123, 133, 131, 135);
    /* Another crossing at the MB(0,1) centre (E=4,Y=20). */
    dc_paint_v(s->y, 32, 4, 20, 4, 118, 120, 124, 132, 130, 134);
    dc_paint_h(s->y, 32, 20, 0, 8, 120, 122, 125, 131, 129, 133);

    TASK_CHECK(dc_run_scene(s, &o) == 0);

    /* Order has observable effect: crossing neighbourhoods differ from the
     * pre-filter input (the vertical-then-horizontal sequence really wrote
     * through the crossings). */
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 32, 17, 17, 7, 7) >= 4);
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 32, 0, 17, 8, 7) >= 2);

    dc_out_free(&o);
    dc_scene_free(s);
    return 0;
}

/* O2: macroblock-raster cascade across MB rows: the bottom-band horizontal
 * edges of the upper MB row write rows that the top outer horizontal edges
 * of the lower MB row later read (p2/p1/p0 rows of the lower edge overlap
 * the q1/q2/q3 writes of the upper bottom edge). */
static int case_order_mb_raster_cascade(void) {
    dc_grid_t *s = dc_scene_new(3, 2, 128); /* 48x32 */
    dc_out_t o;

    dc_gentle_field(s->y, s->cb, s->cr, 3, 2, 9);
    for (int my = 0; my < 2; ++my)
        for (int mx = 0; mx < 3; ++mx) {
            dc_mb_t *m = &s->mb[my][mx];
            m->kind = DC_MB_INTRA; m->qp_y = 27; m->idc = 0; m->slice_id = 0;
        }
    /* The y=16 MB-row boundary: lower row top outer edge Y=16 across all
     * columns, with a profile whose p-side rows 13..15 overlap the upper
     * row's last inner horizontal edge Y=12 update neighbourhood. */
    dc_paint_h(s->y, 48, 16, 0, 48, 118, 120, 123, 129, 131, 133);
    /* Upper row bottom inner horizontal edge at Y=12 (band b=3) profile. */
    dc_paint_h(s->y, 48, 12, 0, 48, 116, 119, 122, 128, 130, 132);
    /* Vertical crossings at every MB column boundary. */
    dc_paint_v(s->y, 48, 16, 0, 16, 119, 121, 124, 130, 129, 132);
    dc_paint_v(s->y, 48, 32, 0, 16, 119, 121, 124, 130, 129, 132);
    dc_paint_v(s->y, 48, 16, 16, 16, 119, 121, 124, 130, 129, 132);
    dc_paint_v(s->y, 48, 32, 16, 16, 119, 121, 124, 130, 129, 132);

    TASK_CHECK(dc_run_scene(s, &o) == 0);
    TASK_CHECK(dc_region_changed(o.prod_y, s->y, 48, 0, 10, 48, 9) >= 16);
    /* Sentinels around the slab are checked inside dc_run_scene. */

    dc_out_free(&o);
    dc_scene_free(s);
    return 0;
}

/* O3: chroma-plane ordering at the chroma cross (MB centre x=4/y=4 in
 * chroma coordinates) and MB-grid edges; Cb and Cr are both compared. */
static int case_order_chroma_cross_edges(void) {
    dc_grid_t *s = dc_scene_new(2, 2, 128); /* 32x32 Y, 16x16 Cb/Cr */
    dc_out_t o;

    for (int my = 0; my < 2; ++my)
        for (int mx = 0; mx < 2; ++mx) {
            dc_mb_t *m = &s->mb[my][mx];
            m->kind = DC_MB_INTRA; m->qp_y = 28; m->idc = 0; m->slice_id = 0;
        }
    /* Chroma MB-grid vertical edge E=8 (x=8) and centre vertical E=4;
     * chroma horizontal grid edge Y=8 and centre Y=4, with crossing
     * profiles on both Cb and Cr. */
    dc_paint_v(s->cb, 16, 8, 0, 8, 118, 120, 123, 129, 131, 133);
    dc_paint_v(s->cr, 16, 8, 0, 8, 118, 120, 123, 129, 131, 133);
    dc_paint_h(s->cb, 16, 8, 0, 16, 118, 120, 123, 129, 131, 133);
    dc_paint_h(s->cr, 16, 8, 0, 16, 118, 120, 123, 129, 131, 133);
    dc_paint_v(s->cb, 16, 4, 0, 8, 120, 122, 124, 130, 128, 126);
    dc_paint_v(s->cr, 16, 4, 0, 8, 120, 122, 124, 130, 128, 126);
    dc_paint_h(s->cb, 16, 4, 0, 16, 120, 122, 124, 130, 128, 126);
    dc_paint_h(s->cr, 16, 4, 0, 16, 120, 122, 124, 130, 128, 126);

    TASK_CHECK(dc_run_scene(s, &o) == 0);
    TASK_CHECK(dc_region_changed(o.prod_cb, s->cb, 16, 2, 2, 12, 12) >= 4);
    TASK_CHECK(dc_region_changed(o.prod_cr, s->cr, 16, 2, 2, 12, 12) >= 4);

    dc_out_free(&o);
    dc_scene_free(s);
    return 0;
}

/* ======================================================================= */
/* Public entry regression: hand-built Annex-B stream through               */
/* h264bsdDecode -> h264bsdNextOutputPicture. 4x2 MB (64x32), one IDR of    */
/* I_PCM pictures, then a P picture split into two slices (different         */
/* sliceIds) containing an I_PCM MB plus zero-MV P_L0_16x16 MBs with        */
/* deblocking enabled (slice A idc=0 with nonzero alpha/beta offsets,       */
/* slice B idc=2). The independent reference is built from the exact        */
/* encoded content and the library's actual QP conventions (I_PCM MBs carry */
/* qpY=0 in mbStorage).                                                    */
/* ======================================================================= */

typedef struct { uint8_t b[32768]; size_t bits; } dc_bw_t;
static void dc_bw_bit(dc_bw_t *w, unsigned v) {
    if (v & 1) w->b[w->bits / 8] |= (uint8_t)(1u << (7 - w->bits % 8));
    w->bits++;
}
static void dc_bw_fixed(dc_bw_t *w, unsigned v, unsigned n) { while (n--) dc_bw_bit(w, (v >> n) & 1); }
static void dc_bw_ue(dc_bw_t *w, unsigned v) {
    unsigned n = 0, q = v + 1; while (q >> ++n) {}
    for (unsigned i = 1; i < n; ++i) dc_bw_bit(w, 0);
    dc_bw_fixed(w, v + 1, n);
}
static void dc_bw_se(dc_bw_t *w, int v) { dc_bw_ue(w, v <= 0 ? (unsigned)(-2 * v) : (unsigned)(2 * v - 1)); }
static void dc_bw_align(dc_bw_t *w) { while (w->bits % 8) dc_bw_bit(w, 0); }
static void dc_bw_trail(dc_bw_t *w) { dc_bw_bit(w, 1); dc_bw_align(w); }
static size_t dc_nal_wrap(uint8_t *dst, size_t cap, size_t n, unsigned header, dc_bw_t *w) {
    unsigned zeros = 0;
    if (n + w->bits / 8 + 8 > cap) { printf("DC stream cap\n"); exit(2); }
    dst[n++] = 0; dst[n++] = 0; dst[n++] = 0; dst[n++] = 1; dst[n++] = (uint8_t)header;
    for (size_t i = 0; i < w->bits / 8; ++i) {
        unsigned c = w->b[i];
        if (zeros >= 2 && c <= 3) { dst[n++] = 3; zeros = 0; }
        dst[n++] = (uint8_t)c;
        zeros = (c == 0) ? zeros + 1 : 0;
    }
    memset(w, 0, sizeof(*w));
    return n;
}
static void dc_pcm_payload(dc_bw_t *w, const uint8_t *y, const uint8_t *cb, const uint8_t *cr,
                           int W, int C, int mx, int my) {
    for (int yy = 0; yy < 16; ++yy)
        for (int xx = 0; xx < 16; ++xx)
            dc_bw_fixed(w, y[(my * 16 + yy) * W + mx * 16 + xx], 8);
    for (int yy = 0; yy < 8; ++yy)
        for (int xx = 0; xx < 8; ++xx)
            dc_bw_fixed(w, cb[(my * 8 + yy) * C + mx * 8 + xx], 8);
    for (int yy = 0; yy < 8; ++yy)
        for (int xx = 0; xx < 8; ++xx)
            dc_bw_fixed(w, cr[(my * 8 + yy) * C + mx * 8 + xx], 8);
}

#define DC_STMW 4
#define DC_STMH 2
#define DC_STLW (DC_STMW * 16)
#define DC_STCW (DC_STMW * 8)

static void dc_stream_base(uint8_t *y, uint8_t *cb, uint8_t *cr, unsigned seed) {
    for (int yy = 0; yy < DC_STMH * 16; ++yy)
        for (int xx = 0; xx < DC_STLW; ++xx)
            y[yy * DC_STLW + xx] = (uint8_t)((seed + xx * 3 + yy * 5 + (xx % 16) * 7 + (yy % 16) * 11) % 200 + 28);
    for (int yy = 0; yy < DC_STMH * 8; ++yy)
        for (int xx = 0; xx < DC_STCW; ++xx) {
            cb[yy * DC_STCW + xx] = (uint8_t)((seed * 2 + xx * 5 + yy * 3 + xx % 8 + yy % 8) % 200 + 28);
            cr[yy * DC_STCW + xx] = (uint8_t)((seed * 3 + xx * 7 + yy * 2 + (xx % 8) * 3 + yy % 8) % 200 + 28);
        }
}
static void dc_stream_edge16(uint8_t *y, uint8_t *cb, uint8_t *cr) {
    static const int prof[8] = {120, 121, 122, 123, 125, 126, 127, 128};
    for (int yy = 0; yy < 16; ++yy)
        for (int k = 0; k < 8; ++k) y[yy * DC_STLW + 12 + k] = (uint8_t)prof[k];
    for (int yy = 0; yy < 8; ++yy) {
        cb[yy * DC_STCW + 6] = 122; cb[yy * DC_STCW + 7] = 123;
        cb[yy * DC_STCW + 8] = 125; cb[yy * DC_STCW + 9] = 126;
        cr[yy * DC_STCW + 6] = 122; cr[yy * DC_STCW + 7] = 123;
        cr[yy * DC_STCW + 8] = 125; cr[yy * DC_STCW + 9] = 126;
    }
}
static void dc_stream_pa(uint8_t *y, uint8_t *cb, uint8_t *cr) {
    for (int yy = 0; yy < 16; ++yy)
        for (int xx = 0; xx < 16; ++xx)
            y[yy * DC_STLW + xx] = (uint8_t)(((xx * 5 + yy * 9 + 77) % 180) + 40);
    for (int yy = 0; yy < 8; ++yy)
        for (int xx = 0; xx < 8; ++xx) {
            cb[yy * DC_STCW + xx] = (uint8_t)(((xx * 3 + yy * 5 + 31) % 180) + 40);
            cr[yy * DC_STCW + xx] = (uint8_t)(((xx * 7 + yy * 2 + 53) % 180) + 40);
        }
    static const int prof[4] = {120, 121, 122, 123};
    for (int yy = 0; yy < 16; ++yy)
        for (int k = 0; k < 4; ++k) y[yy * DC_STLW + 12 + k] = (uint8_t)prof[k];
    for (int yy = 0; yy < 8; ++yy) {
        cb[yy * DC_STCW + 6] = 122; cb[yy * DC_STCW + 7] = 123;
        cr[yy * DC_STCW + 6] = 122; cr[yy * DC_STCW + 7] = 123;
    }
}
static void dc_stream_pb(uint8_t *y, uint8_t *cb, uint8_t *cr) {
    for (int yy = 16; yy < 32; ++yy)
        for (int xx = 0; xx < 16; ++xx)
            y[yy * DC_STLW + xx] = (uint8_t)(((xx * 4 + yy * 6 + 91) % 180) + 40);
    for (int yy = 8; yy < 16; ++yy)
        for (int xx = 0; xx < 8; ++xx) {
            cb[yy * DC_STCW + xx] = (uint8_t)(((xx * 6 + yy * 4 + 67) % 180) + 40);
            cr[yy * DC_STCW + xx] = (uint8_t)(((xx * 2 + yy * 8 + 83) % 180) + 40);
        }
}

static size_t dc_build_stream(uint8_t *out, size_t cap,
                               const uint8_t *r0y, const uint8_t *r0cb, const uint8_t *r0cr,
                               const uint8_t *pay, const uint8_t *pacb, const uint8_t *pacr,
                               const uint8_t *pby, const uint8_t *pbcb, const uint8_t *pbcr) {
    size_t n = 0; dc_bw_t w; memset(&w, 0, sizeof(w));
    /* SPS: Baseline, level 1.0, 4x2 MBs. */
    dc_bw_fixed(&w, 66, 8); dc_bw_fixed(&w, 0, 8); dc_bw_fixed(&w, 10, 8);
    dc_bw_ue(&w, 0); dc_bw_ue(&w, 0); dc_bw_ue(&w, 0); dc_bw_ue(&w, 0);
    dc_bw_ue(&w, 2); dc_bw_bit(&w, 0);
    dc_bw_ue(&w, DC_STMW - 1); dc_bw_ue(&w, DC_STMH - 1);
    dc_bw_bit(&w, 1); dc_bw_bit(&w, 1); dc_bw_bit(&w, 0); dc_bw_bit(&w, 0);
    dc_bw_trail(&w); n = dc_nal_wrap(out, cap, n, 0x67, &w);
    /* PPS: CAVLC, deblocking control present. */
    dc_bw_ue(&w, 0); dc_bw_ue(&w, 0); dc_bw_bit(&w, 0); dc_bw_bit(&w, 0); dc_bw_ue(&w, 0);
    dc_bw_ue(&w, 0); dc_bw_ue(&w, 0); dc_bw_bit(&w, 0); dc_bw_fixed(&w, 0, 2);
    dc_bw_se(&w, 0); dc_bw_se(&w, 0); dc_bw_se(&w, 0);
    dc_bw_bit(&w, 1); dc_bw_bit(&w, 0); dc_bw_bit(&w, 0);
    dc_bw_trail(&w); n = dc_nal_wrap(out, cap, n, 0x68, &w);
    /* IDR: one I slice, eight I_PCM MBs carrying R0. */
    dc_bw_ue(&w, 0); dc_bw_ue(&w, 2); dc_bw_ue(&w, 0);
    dc_bw_fixed(&w, 0, 4); dc_bw_ue(&w, 0); dc_bw_fixed(&w, 0, 4);
    dc_bw_bit(&w, 0); dc_bw_bit(&w, 0);
    dc_bw_se(&w, 0); dc_bw_ue(&w, 0); dc_bw_se(&w, 0); dc_bw_se(&w, 0);
    for (int my = 0; my < DC_STMH; ++my)
        for (int mx = 0; mx < DC_STMW; ++mx) {
            dc_bw_ue(&w, 25); dc_bw_align(&w);
            dc_pcm_payload(&w, r0y, r0cb, r0cr, DC_STLW, DC_STCW, mx, my);
        }
    dc_bw_trail(&w); n = dc_nal_wrap(out, cap, n, 0x65, &w);
    /* P slice A: first_mb 0, top row; QP 26; deblock idc=0 with
     * alpha/beta div2 = +6 (filterOffsetA/B = +12). */
    dc_bw_ue(&w, 0); dc_bw_ue(&w, 0); dc_bw_ue(&w, 0);
    dc_bw_fixed(&w, 1, 4); dc_bw_fixed(&w, 4, 4);
    dc_bw_bit(&w, 0); dc_bw_bit(&w, 0); dc_bw_bit(&w, 0);
    dc_bw_se(&w, 0); dc_bw_ue(&w, 0); dc_bw_se(&w, 6); dc_bw_se(&w, 6);
    /* MB0: I_PCM coded in a P slice -> mb_type code 30 (value+1 mapping). */
    dc_bw_ue(&w, 0); dc_bw_ue(&w, 30); dc_bw_align(&w);
    dc_pcm_payload(&w, pay, pacb, pacr, DC_STLW, DC_STCW, 0, 0);
    /* MB1..3: P_L0_16x16 (code 0), zero MVD, cbp 0. */
    for (int mb = 1; mb < 4; ++mb) {
        dc_bw_ue(&w, 0); dc_bw_ue(&w, 0);
        dc_bw_se(&w, 0); dc_bw_se(&w, 0); dc_bw_ue(&w, 0);
    }
    dc_bw_trail(&w); n = dc_nal_wrap(out, cap, n, 0x61, &w);
    /* P slice B: first_mb 4 (bottom row); QP 24; deblock idc=2 (cross-slice
     * outer edges disabled, same-slice inner/outer still processed). */
    dc_bw_ue(&w, 4); dc_bw_ue(&w, 0); dc_bw_ue(&w, 0);
    dc_bw_fixed(&w, 1, 4); dc_bw_fixed(&w, 4, 4);
    dc_bw_bit(&w, 0); dc_bw_bit(&w, 0); dc_bw_bit(&w, 0);
    dc_bw_se(&w, -2); dc_bw_ue(&w, 2); dc_bw_se(&w, 0); dc_bw_se(&w, 0);
    /* MB4: I_PCM. */
    dc_bw_ue(&w, 0); dc_bw_ue(&w, 30); dc_bw_align(&w);
    dc_pcm_payload(&w, pby, pbcb, pbcr, DC_STLW, DC_STCW, 0, 1);
    /* MB5..7: P_L0_16x16 zero MVD. */
    for (int mb = 5; mb < 8; ++mb) {
        dc_bw_ue(&w, 0); dc_bw_ue(&w, 0);
        dc_bw_se(&w, 0); dc_bw_se(&w, 0); dc_bw_ue(&w, 0);
    }
    dc_bw_trail(&w); n = dc_nal_wrap(out, cap, n, 0x61, &w);
    return n;
}

static void dc_stream_frame0_ref(dc_grid_t *g, const uint8_t *y, const uint8_t *cb, const uint8_t *cr) {
    dc_grid_init(g, DC_STMW, DC_STMH);
    dc_grid_alloc_planes(g);
    memcpy(g->y, y, g->y_bytes); memcpy(g->cb, cb, g->c_bytes); memcpy(g->cr, cr, g->c_bytes);
    for (int my = 0; my < DC_STMH; ++my)
        for (int mx = 0; mx < DC_STMW; ++mx) {
            dc_mb_t *m = &g->mb[my][mx];
            /* I_PCM MBs get qpY=0 inside h264bsd; slice offsets are 0. */
            m->kind = DC_MB_INTRA; m->qp_y = 0; m->chroma_offset = 0;
            m->off_a = 0; m->off_b = 0; m->slice_id = 1; m->idc = 0;
        }
    dc_reference_filter(g);
}

static void dc_stream_frame1_ref(dc_grid_t *g,
                                const uint8_t *r0y, const uint8_t *r0cb, const uint8_t *r0cr,
                                const uint8_t *pay, const uint8_t *pacb, const uint8_t *pacr,
                                const uint8_t *pby, const uint8_t *pbcb, const uint8_t *pbcr) {
    dc_grid_init(g, DC_STMW, DC_STMH);
    dc_grid_alloc_planes(g);
    /* Zero-MV P_L0_16x16 MBs copy the (unfiltered, qp0 IDR) R0 picture. */
    memcpy(g->y, r0y, g->y_bytes); memcpy(g->cb, r0cb, g->c_bytes); memcpy(g->cr, r0cr, g->c_bytes);
    /* I_PCM MB0 / MB4 carry their own payloads. */
    for (int yy = 0; yy < 16; ++yy) memcpy(g->y + yy * DC_STLW, pay + yy * DC_STLW, 16);
    for (int yy = 0; yy < 8; ++yy) {
        memcpy(g->cb + yy * DC_STCW, pacb + yy * DC_STCW, 8);
        memcpy(g->cr + yy * DC_STCW, pacr + yy * DC_STCW, 8);
    }
    for (int yy = 16; yy < 32; ++yy) memcpy(g->y + yy * DC_STLW, pby + yy * DC_STLW, 16);
    for (int yy = 8; yy < 16; ++yy) {
        memcpy(g->cb + yy * DC_STCW, pbcb + yy * DC_STCW, 8);
        memcpy(g->cr + yy * DC_STCW, pbcr + yy * DC_STCW, 8);
    }
    for (int my = 0; my < DC_STMH; ++my)
        for (int mx = 0; mx < DC_STMW; ++mx) {
            dc_mb_t *m = &g->mb[my][mx];
            for (int k = 0; k < 16; ++k) { m->coeff[k] = 0; m->ref_id[k] = 0; m->mv_h[k] = 0; m->mv_v[k] = 0; }
            if (my == 0 && mx == 0) {            /* I_PCM in slice A */
                m->kind = DC_MB_INTRA; m->qp_y = 0;
                m->off_a = 12; m->off_b = 12; m->slice_id = 1; m->idc = 0;
            } else if (my == 0) {                /* P in slice A, QP26 */
                m->kind = DC_MB_P16X16; m->qp_y = 26;
                m->off_a = 12; m->off_b = 12; m->slice_id = 1; m->idc = 0;
            } else if (mx == 0) {                /* I_PCM in slice B */
                m->kind = DC_MB_INTRA; m->qp_y = 0;
                m->off_a = 0; m->off_b = 0; m->slice_id = 2; m->idc = 2;
            } else {                             /* P in slice B, QP24 */
                m->kind = DC_MB_P16X16; m->qp_y = 24;
                m->off_a = 0; m->off_b = 0; m->slice_id = 2; m->idc = 2;
            }
        }
    dc_reference_filter(g);
}

static int dc_stream_plane_ok(const char *tag, int frame, const uint8_t *got,
                              const uint8_t *exp, int st, int ht) {
    int x, y; unsigned va, vb;
    if (dc_first_diff(got, exp, st, ht, &x, &y, &va, &vb)) {
        printf("STREAM_DIFF frame=%d plane=%s first=(%d,%d) decoder=%u ref=%u\n",
               frame, tag, x, y, va, vb);
        return 1;
    }
    printf("STREAM_PLANE_OK frame=%d %s bytes=%zu\n", frame, tag, (size_t)st * ht);
    return 0;
}

static int case_public_decode_mixed_slice_stream(void) {
    static uint8_t stream[32768];
    static uint8_t r0y[DC_STLW * DC_STMH * 16], r0cb[DC_STCW * DC_STMH * 8], r0cr[DC_STCW * DC_STMH * 8];
    static uint8_t pay[DC_STLW * DC_STMH * 16], pacb[DC_STCW * DC_STMH * 8], pacr[DC_STCW * DC_STMH * 8];
    static uint8_t pby[DC_STLW * DC_STMH * 16], pbcb[DC_STCW * DC_STMH * 8], pbcr[DC_STCW * DC_STMH * 8];
    storage_t dec;
    size_t n, off = 0;
    unsigned pics = 0, steps = 0, errors = 0;
    uint8_t *frame[2][3] = {{0,0,0},{0,0,0}};
    dc_grid_t g0, g1;
    int rc = 0;

    dc_stream_base(r0y, r0cb, r0cr, 11);
    dc_stream_edge16(r0y, r0cb, r0cr);
    memset(pay, 0, sizeof(pay)); memset(pacb, 0, sizeof(pacb)); memset(pacr, 0, sizeof(pacr));
    dc_stream_pa(pay, pacb, pacr);
    memset(pby, 0, sizeof(pby)); memset(pbcb, 0, sizeof(pbcb)); memset(pbcr, 0, sizeof(pbcr));
    dc_stream_pb(pby, pbcb, pbcr);

    n = dc_build_stream(stream, sizeof(stream), r0y, r0cb, r0cr,
                        pay, pacb, pacr, pby, pbcb, pbcr);
    TASK_CHECK(n > 100 && n < sizeof(stream));

    TASK_CHECK(h264bsdInit(&dec, HANTRO_FALSE) == HANTRO_OK);
    for (;;) {
        u32 used = 0;
        u32 r = h264bsdDecode(&dec, stream + off, (u32)(n - off), 0, &used);
        ++steps;
        TASK_CHECK(steps < 100);
        TASK_CHECK(used <= n - off);
        off += used;
        if (r == H264BSD_ERROR || r == H264BSD_PARAM_SET_ERROR || r == H264BSD_MEMALLOC_ERROR) {
            printf("STREAM_DECODE_ERROR r=%u off=%zu\n", r, off);
            errors++;
            break;
        }
        for (;;) {
            u32 id, idr, errs;
            u8 *p = h264bsdNextOutputPicture(&dec, &id, &idr, &errs);
            if (!p) break;
            TASK_CHECK(errs == 0);
            TASK_CHECK(pics < 2);
            {
                size_t cb = (size_t)DC_STCW * DC_STMH * 8;
                uint8_t *fy = (uint8_t *)malloc((size_t)DC_STLW * DC_STMH * 16);
                uint8_t *fc = (uint8_t *)malloc(cb);
                uint8_t *fr = (uint8_t *)malloc(cb);
                TASK_CHECK(fy && fc && fr);
                memcpy(fy, p, (size_t)DC_STLW * DC_STMH * 16);
                memcpy(fc, p + (size_t)DC_STLW * DC_STMH * 16, cb);
                memcpy(fr, p + (size_t)DC_STLW * DC_STMH * 16 + cb, cb);
                frame[pics][0] = fy; frame[pics][1] = fc; frame[pics][2] = fr;
                ++pics;
            }
        }
        if (off >= n) break;
    }
    h264bsdFlushBuffer(&dec);
    for (;;) {
        u32 id, idr, errs;
        u8 *p = h264bsdNextOutputPicture(&dec, &id, &idr, &errs);
        if (!p) break;
        TASK_CHECK(errs == 0);
        TASK_CHECK(pics < 2);
        {
            size_t cb = (size_t)DC_STCW * DC_STMH * 8;
            uint8_t *fy = (uint8_t *)malloc((size_t)DC_STLW * DC_STMH * 16);
            uint8_t *fc = (uint8_t *)malloc(cb);
            uint8_t *fr = (uint8_t *)malloc(cb);
            TASK_CHECK(fy && fc && fr);
            memcpy(fy, p, (size_t)DC_STLW * DC_STMH * 16);
            memcpy(fc, p + (size_t)DC_STLW * DC_STMH * 16, cb);
            memcpy(fr, p + (size_t)DC_STLW * DC_STMH * 16 + cb, cb);
            frame[pics][0] = fy; frame[pics][1] = fc; frame[pics][2] = fr;
            ++pics;
        }
    }
    h264bsdShutdown(&dec);

    TASK_CHECK(pics == 2);
    TASK_CHECK(errors == 0);

    dc_stream_frame0_ref(&g0, r0y, r0cb, r0cr);
    dc_stream_frame1_ref(&g1, r0y, r0cb, r0cr, pay, pacb, pacr, pby, pbcb, pbcr);

    rc |= dc_stream_plane_ok("Y", 0, frame[0][0], g0.y, DC_STLW, DC_STMH * 16);
    rc |= dc_stream_plane_ok("Cb", 0, frame[0][1], g0.cb, DC_STCW, DC_STMH * 8);
    rc |= dc_stream_plane_ok("Cr", 0, frame[0][2], g0.cr, DC_STCW, DC_STMH * 8);
    rc |= dc_stream_plane_ok("Y", 1, frame[1][0], g1.y, DC_STLW, DC_STMH * 16);
    rc |= dc_stream_plane_ok("Cb", 1, frame[1][1], g1.cb, DC_STCW, DC_STMH * 8);
    rc |= dc_stream_plane_ok("Cr", 1, frame[1][2], g1.cr, DC_STCW, DC_STMH * 8);
    TASK_CHECK(rc == 0);

    /* The enabled deblock path visibly rewrote the crafted x=16 strong
     * edge in frame 1 through the real decoder. */
    TASK_CHECK(dc_region_changed(frame[1][0], r0y, DC_STLW, 12, 0, 8, 16) >= 4 ||
               dc_region_changed(frame[1][0], pay, DC_STLW, 12, 0, 4, 16) >= 1);

    dc_grid_free_planes(&g0);
    dc_grid_free_planes(&g1);
    for (unsigned f = 0; f < pics; ++f)
        for (int p = 0; p < 3; ++p) free(frame[f][p]);
    return 0;
}

/* ======================================================================= */
/* Registration                                                            */
/* ======================================================================= */

const struct task_case task_cases[] = {
    { "strength", "partition_branches_16x16_16x8_8x16_8x8", case_strength_partition_branches },
    { "strength", "edge_decision_matrix_intra_residual_ref_mv", case_strength_decision_matrix },
    { "strength", "slice_id_and_disable_idc_ownership", case_strength_slice_idc_ownership },
    { "strength", "public_decode_mixed_ip_two_slices_stream", case_public_decode_mixed_slice_stream },

    { "threshold", "chroma_qp_mapping_nonlinear_offsets", case_threshold_chroma_qp_mapping },
    { "threshold", "gates_tc_clipping_and_strong_neighbours", case_threshold_gates_tc_strong },
    { "threshold", "luma_qp_rounding_offsets_clamp", case_threshold_luma_qp_offsets_clamp },

    { "order", "luma_cross_directions_vertical_before_horizontal", case_order_luma_cross_directions },
    { "order", "mb_raster_cascade_across_rows", case_order_mb_raster_cascade },
    { "order", "chroma_cross_edges_ordering", case_order_chroma_cross_edges }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
