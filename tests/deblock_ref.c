/*
 * Independent coordinate-grid deblocking reference (C99, standard library).
 *
 * Provenance of the constant tables below
 * ---------------------------------------
 * The four tables are the normative constants of the H.264 deblocking
 * process as published in ITU-T Rec. H.264 | ISO/IEC 14496-10 (Advanced
 * Video Coding), clause 8.7.2 "Deblocking filter process":
 *   - dc_alpha_table  = alpha  as a function of indexA  (Table 8-16 in the
 *                       common numbering of the 2014/2016 editions),
 *   - dc_beta_table   = beta   as a function of indexB  (Table 8-17),
 *   - dc_tc0_table    = tC0    for indexA and bS-1 in {0,1,2} (Table 8-18),
 *   - dc_chroma_qp_table = QP_C mapping from QP_Y + chroma_qp_index_offset
 *                       (Table 8-14 "Mapping of QP_Y to QP_C").
 * They are standard constants, not copied from the production arrays: the
 * values are written out here from the specification text. Every compliant
 * decoder (including h264bsd) must use these same numbers.
 *
 * The sample arithmetic below is the integer form of the equations in
 * clause 8.7.2.2 (filtering for bS < 4) and 8.7.2.3 (filtering for
 * bS == 4), expressed through natural pixel/block coordinates instead of the
 * library's expanded storage index tables.
 */
#include "deblock_ref.h"

#include <stdlib.h>

/* ----------------------------------------------------------------------- */
/* Standard tables (QP index 0..51)                                        */
/* ----------------------------------------------------------------------- */

const unsigned dc_alpha_table[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    4, 4, 5, 6, 7, 8, 9, 10, 12, 13, 15, 17, 20, 22, 25, 28,
    32, 36, 40, 45, 50, 56, 63, 71, 80, 90, 101, 113, 127, 144,
    162, 182, 203, 226, 255, 255
};

const unsigned dc_beta_table[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 6, 6, 7, 7, 8, 8,
    9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15,
    16, 16, 17, 17, 18, 18
};

/* dc_tc0_table[indexA][bS-1], bS in {1,2,3}. */
const unsigned dc_tc0_table[52][3] = {
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,1},{0,0,1},{0,0,1},{0,0,1},{0,1,1},{0,1,1},{1,1,1},
    {1,1,1},{1,1,1},{1,1,1},{1,1,2},{1,1,2},{1,1,2},{1,1,2},{1,2,3},
    {1,2,3},{2,2,3},{2,2,4},{2,3,4},{2,3,4},{3,3,5},{3,4,6},{3,4,6},
    {4,5,7},{4,5,8},{4,6,9},{5,7,10},{6,8,11},{6,8,13},{7,10,14},{8,11,16},
    {9,12,18},{10,13,20},{11,15,23},{13,17,25}
};

/* QP_C = dc_chroma_qp_table[Clip(QP_Y + chromaQpIndexOffset, 0, 51)]. */
const unsigned dc_chroma_qp_table[52] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,
    20,21,22,23,24,25,26,27,28,29,29,30,31,32,32,33,34,34,35,35,
    36,36,37,37,37,38,38,38,39,39,39,39
};

/* ----------------------------------------------------------------------- */
/* Small helpers                                                           */
/* ----------------------------------------------------------------------- */

static int dc_clamp(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int dc_abs(int v) { return v < 0 ? -v : v; }

static int dc_clip8(int v) { return dc_clamp(v, 0, 255); }

/* A planar byte plane with an explicit row stride. All coordinates are
 * natural pixel coordinates inside the whole picture. */
typedef struct {
    uint8_t *p;
    int stride;
} dc_plane_t;

static int dc_get(const dc_plane_t *pl, int x, int y) {
    return pl->p[y * pl->stride + x];
}

static void dc_put(const dc_plane_t *pl, int x, int y, int v) {
    pl->p[y * pl->stride + x] = (uint8_t)v;
}

/* ----------------------------------------------------------------------- */
/* Threshold derivation (spec 8.7.2.2)                                    */
/* ----------------------------------------------------------------------- */

static void dc_thr_from_indices(int qa, int qb, int off_a, int off_b,
                                dc_thr_t *t) {
    int ia = dc_clamp(qa + off_a, 0, 51);
    int ib = dc_clamp(qb + off_b, 0, 51);
    t->index_a = ia;
    t->index_b = ib;
    t->alpha = dc_alpha_table[ia];
    t->beta = dc_beta_table[ib];
    t->tc[0] = dc_tc0_table[ia][0];
    t->tc[1] = dc_tc0_table[ia][1];
    t->tc[2] = dc_tc0_table[ia][2];
}

void dc_thr_luma_inner(const dc_mb_t *m, dc_thr_t *t) {
    dc_thr_from_indices(m->qp_y, m->qp_y, m->off_a, m->off_b, t);
}

void dc_thr_luma_outer(const dc_mb_t *owner, const dc_mb_t *neighbour,
                       dc_thr_t *t) {
    int qp = owner->qp_y;
    if (neighbour->qp_y != qp) {
        /* rounded average of the two luma QPs, then the owner offsets */
        int qp_av = (qp + neighbour->qp_y + 1) >> 1;
        dc_thr_from_indices(qp_av, qp_av, owner->off_a, owner->off_b, t);
    } else {
        dc_thr_luma_inner(owner, t);
    }
}

void dc_thr_chroma_inner(const dc_mb_t *m, dc_thr_t *t) {
    int qpc = (int)dc_chroma_qp_table[dc_clamp(m->qp_y + m->chroma_offset,
                                              0, 51)];
    dc_thr_from_indices(qpc, qpc, m->off_a, m->off_b, t);
}

void dc_thr_chroma_outer(const dc_mb_t *owner, const dc_mb_t *neighbour,
                        dc_thr_t *t) {
    /* Each side's luma QP is clipped with the (owner slice's) chroma QP
     * offset and mapped through QP_C separately; only then is the rounded
     * average taken. Averaging the luma QPs before the non-linear mapping
     * is a different (incorrect) computation. */
    int qp_owner = (int)dc_chroma_qp_table[
        dc_clamp(owner->qp_y + owner->chroma_offset, 0, 51)];
    if (neighbour->qp_y != owner->qp_y) {
        int qp_neighbour = (int)dc_chroma_qp_table[
            dc_clamp(neighbour->qp_y + owner->chroma_offset, 0, 51)];
        int qp_av = (qp_owner + qp_neighbour + 1) >> 1;
        dc_thr_from_indices(qp_av, qp_av, owner->off_a, owner->off_b, t);
    } else {
        dc_thr_from_indices(qp_owner, qp_owner, owner->off_a,
                            owner->off_b, t);
    }
}

/* ----------------------------------------------------------------------- */
/* Boundary strength, coordinate rule (spec 8.7.2.1)                        */
/* ----------------------------------------------------------------------- */

/* Strength of one edge segment joining natural 4x4 blocks (m1,k1) and
 * (m2,k2). outer_edge is nonzero for a macroblock-grid edge (the MB left/
 * top border owned by m1); inner edges join two blocks of the same MB. */
static int dc_segment_bs(const dc_mb_t *m1, int k1,
                         const dc_mb_t *m2, int k2, int outer_edge) {
    int intra1 = (m1->kind == DC_MB_INTRA);
    int intra2 = (m2->kind == DC_MB_INTRA);

    if (outer_edge && (intra1 || intra2))
        return 4;
    if (intra1 || intra2)
        return 3;

    /* Both sides are inter-coded: residual presence dominates. */
    if (m1->coeff[k1] != 0 || m2->coeff[k2] != 0)
        return 2;

    /* Reference picture identity is the storage identity, not the numeric
     * refPic index: the adapter gives distinct ids to distinct real refs. */
    if (m1->ref_id[k1] != m2->ref_id[k2])
        return 1;

    /* MV components are quarter-pel units; the spec threshold is 4 units. */
    if (dc_abs(m1->mv_h[k1] - m2->mv_h[k2]) >= 4 ||
        dc_abs(m1->mv_v[k1] - m2->mv_v[k2]) >= 4)
        return 1;

    return 0;
}

/* ----------------------------------------------------------------------- */
/* Filter primitives: exact integer forms of spec 8.7.2.2/8.7.2.3          */
/* ----------------------------------------------------------------------- */

/* Luma vertical edge at boundary column E (p side is E-1/E-2/..., q side
 * E/E+1/...), four rows starting at y0. */
static void dc_luma_ver(dc_plane_t *pl, int E, int y0, int bs,
                        const dc_thr_t *thr) {
    int alpha = (int)thr->alpha;
    int beta = (int)thr->beta;

    if (bs < 4) {
        int tc = (int)thr->tc[bs - 1];
        int tmp = tc;
        int r;
        for (r = 0; r < 4; ++r) {
            int y = y0 + r;
            int p1 = dc_get(pl, E - 2, y);
            int p0 = dc_get(pl, E - 1, y);
            int q0 = dc_get(pl, E, y);
            int q1 = dc_get(pl, E + 1, y);

            if (dc_abs(p0 - q0) < alpha &&
                dc_abs(p1 - p0) < beta &&
                dc_abs(q1 - q0) < beta) {
                int p2 = dc_get(pl, E - 3, y);
                int q2 = dc_get(pl, E + 2, y);

                if (dc_abs(p2 - p0) < beta) {
                    int val = (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1;
                    dc_put(pl, E - 2, y, p1 + dc_clamp(val, -tc, tc));
                    ++tmp;
                }
                if (dc_abs(q2 - q0) < beta) {
                    int val = (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1;
                    dc_put(pl, E + 1, y, q1 + dc_clamp(val, -tc, tc));
                    ++tmp;
                }

                {
                    int val = ((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3);
                    int delta = dc_clamp(val, -tmp, tmp);
                    dc_put(pl, E - 1, y, dc_clip8(p0 + delta));
                    dc_put(pl, E, y, dc_clip8(q0 - delta));
                    tmp = tc;
                }
            }
        }
    } else {
        int r;
        for (r = 0; r < 4; ++r) {
            int y = y0 + r;
            int p1 = dc_get(pl, E - 2, y);
            int p0 = dc_get(pl, E - 1, y);
            int q0 = dc_get(pl, E, y);
            int q1 = dc_get(pl, E + 1, y);

            if (dc_abs(p0 - q0) < alpha &&
                dc_abs(p1 - p0) < beta &&
                dc_abs(q1 - q0) < beta) {
                int strong_flag =
                    dc_abs(p0 - q0) < ((alpha >> 2) + 2);
                int p2 = dc_get(pl, E - 3, y);
                int q2 = dc_get(pl, E + 2, y);

                if (strong_flag && dc_abs(p2 - p0) < beta) {
                    int t = p1 + p0 + q0;
                    dc_put(pl, E - 1, y, (p2 + 2 * t + q1 + 4) >> 3);
                    dc_put(pl, E - 2, y, (p2 + t + 2) >> 2);
                    dc_put(pl, E - 3, y,
                           (2 * dc_get(pl, E - 4, y) + 3 * p2 + t + 4) >> 3);
                } else {
                    dc_put(pl, E - 1, y, (2 * p1 + p0 + q1 + 2) >> 2);
                }

                if (strong_flag && dc_abs(q2 - q0) < beta) {
                    int t = p0 + q0 + q1;
                    dc_put(pl, E, y, (p1 + 2 * t + q2 + 4) >> 3);
                    dc_put(pl, E + 1, y, (t + q2 + 2) >> 2);
                    dc_put(pl, E + 2, y,
                           (2 * dc_get(pl, E + 3, y) + 3 * q2 + t + 4) >> 3);
                } else {
                    dc_put(pl, E, y, (2 * q1 + q0 + p1 + 2) >> 2);
                }
            }
        }
    }
}

/* Luma horizontal edge at boundary row Y (p side Y-1/..., q side Y/...),
 * four columns starting at x0. */
static void dc_luma_hor(dc_plane_t *pl, int Y, int x0, int bs,
                        const dc_thr_t *thr) {
    int alpha = (int)thr->alpha;
    int beta = (int)thr->beta;

    if (bs < 4) {
        int tc = (int)thr->tc[bs - 1];
        int tmp = tc;
        int c;
        for (c = 0; c < 4; ++c) {
            int x = x0 + c;
            int p1 = dc_get(pl, x, Y - 2);
            int p0 = dc_get(pl, x, Y - 1);
            int q0 = dc_get(pl, x, Y);
            int q1 = dc_get(pl, x, Y + 1);

            if (dc_abs(p0 - q0) < alpha &&
                dc_abs(p1 - p0) < beta &&
                dc_abs(q1 - q0) < beta) {
                int p2 = dc_get(pl, x, Y - 3);
                int q2 = dc_get(pl, x, Y + 2);

                if (dc_abs(p2 - p0) < beta) {
                    int val = (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1;
                    dc_put(pl, x, Y - 2, p1 + dc_clamp(val, -tc, tc));
                    ++tmp;
                }
                if (dc_abs(q2 - q0) < beta) {
                    int val = (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1;
                    dc_put(pl, x, Y + 1, q1 + dc_clamp(val, -tc, tc));
                    ++tmp;
                }

                {
                    int val = ((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3);
                    int delta = dc_clamp(val, -tmp, tmp);
                    dc_put(pl, x, Y - 1, dc_clip8(p0 + delta));
                    dc_put(pl, x, Y, dc_clip8(q0 - delta));
                    tmp = tc;
                }
            }
        }
    } else {
        int c;
        for (c = 0; c < 4; ++c) {
            int x = x0 + c;
            int p1 = dc_get(pl, x, Y - 2);
            int p0 = dc_get(pl, x, Y - 1);
            int q0 = dc_get(pl, x, Y);
            int q1 = dc_get(pl, x, Y + 1);

            if (dc_abs(p0 - q0) < alpha &&
                dc_abs(p1 - p0) < beta &&
                dc_abs(q1 - q0) < beta) {
                int strong_flag =
                    dc_abs(p0 - q0) < ((alpha >> 2) + 2);
                int p2 = dc_get(pl, x, Y - 3);
                int q2 = dc_get(pl, x, Y + 2);

                if (strong_flag && dc_abs(p2 - p0) < beta) {
                    int t = p1 + p0 + q0;
                    dc_put(pl, x, Y - 1, (p2 + 2 * t + q1 + 4) >> 3);
                    dc_put(pl, x, Y - 2, (p2 + t + 2) >> 2);
                    dc_put(pl, x, Y - 3,
                           (2 * dc_get(pl, x, Y - 4) + 3 * p2 + t + 4) >> 3);
                } else {
                    dc_put(pl, x, Y - 1, (2 * p1 + p0 + q1 + 2) >> 2);
                }

                if (strong_flag && dc_abs(q2 - q0) < beta) {
                    int t = p0 + q0 + q1;
                    dc_put(pl, x, Y, (p1 + 2 * t + q2 + 4) >> 3);
                    dc_put(pl, x, Y + 1, (t + q2 + 2) >> 2);
                    dc_put(pl, x, Y + 2,
                           (2 * dc_get(pl, x, Y + 3) + 3 * q2 + t + 4) >> 3);
                } else {
                    dc_put(pl, x, Y, (2 * q1 + q0 + p1 + 2) >> 2);
                }
            }
        }
    }
}

/* Chroma vertical edge at boundary column E, two rows starting at y0. */
static void dc_chroma_ver(dc_plane_t *pl, int E, int y0, int bs,
                           const dc_thr_t *thr) {
    int alpha = (int)thr->alpha;
    int beta = (int)thr->beta;
    int tc = (int)thr->tc[bs - 1] + 1;
    int r;
    for (r = 0; r < 2; ++r) {
        int y = y0 + r;
        int p1 = dc_get(pl, E - 2, y);
        int p0 = dc_get(pl, E - 1, y);
        int q0 = dc_get(pl, E, y);
        int q1 = dc_get(pl, E + 1, y);

        if (dc_abs(p0 - q0) < alpha &&
            dc_abs(p1 - p0) < beta &&
            dc_abs(q1 - q0) < beta) {
            if (bs < 4) {
                int val = ((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3);
                int delta = dc_clamp(val, -tc, tc);
                dc_put(pl, E - 1, y, dc_clip8(p0 + delta));
                dc_put(pl, E, y, dc_clip8(q0 - delta));
            } else {
                dc_put(pl, E - 1, y, (2 * p1 + p0 + q1 + 2) >> 2);
                dc_put(pl, E, y, (2 * q1 + q0 + p1 + 2) >> 2);
            }
        }
    }
}

/* Chroma horizontal edge at boundary row Y, two columns starting at x0. */
static void dc_chroma_hor(dc_plane_t *pl, int Y, int x0, int bs,
                           const dc_thr_t *thr) {
    int alpha = (int)thr->alpha;
    int beta = (int)thr->beta;
    int tc = (int)thr->tc[bs - 1] + 1;
    int c;
    for (c = 0; c < 2; ++c) {
        int x = x0 + c;
        int p1 = dc_get(pl, x, Y - 2);
        int p0 = dc_get(pl, x, Y - 1);
        int q0 = dc_get(pl, x, Y);
        int q1 = dc_get(pl, x, Y + 1);

        if (dc_abs(p0 - q0) < alpha &&
            dc_abs(p1 - p0) < beta &&
            dc_abs(q1 - q0) < beta) {
            if (bs < 4) {
                int val = ((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3);
                int delta = dc_clamp(val, -tc, tc);
                dc_put(pl, x, Y - 1, dc_clip8(p0 + delta));
                dc_put(pl, x, Y, dc_clip8(q0 - delta));
            } else {
                dc_put(pl, x, Y - 1, (2 * p1 + p0 + q1 + 2) >> 2);
                dc_put(pl, x, Y, (2 * q1 + q0 + p1 + 2) >> 2);
            }
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Grid lifecycle and the ordered whole-picture reference                   */
/* ----------------------------------------------------------------------- */

void dc_grid_init(dc_grid_t *g, int mw, int mh) {
    int my, mx;
    g->mw = mw;
    g->mh = mh;
    g->y = NULL;
    g->cb = NULL;
    g->cr = NULL;
    g->y_bytes = (size_t)mw * mh * 256;
    g->c_bytes = (size_t)mw * mh * 64;
    for (my = 0; my < DC_MAX_MH; ++my)
        for (mx = 0; mx < DC_MAX_MW; ++mx) {
            dc_mb_t *m = &g->mb[my][mx];
            int k;
            m->kind = DC_MB_P16X16;
            m->qp_y = 26;
            m->chroma_offset = 0;
            m->off_a = 0;
            m->off_b = 0;
            m->slice_id = 0;
            m->idc = 0;
            for (k = 0; k < 16; ++k) {
                m->coeff[k] = 0;
                m->ref_id[k] = 0;
                m->mv_h[k] = 0;
                m->mv_v[k] = 0;
            }
        }
}

int dc_grid_alloc_planes(dc_grid_t *g) {
    g->y = (uint8_t *)malloc(g->y_bytes);
    g->cb = (uint8_t *)malloc(g->c_bytes);
    g->cr = (uint8_t *)malloc(g->c_bytes);
    if (!g->y || !g->cb || !g->cr) {
        free(g->y); free(g->cb); free(g->cr);
        g->y = g->cb = g->cr = NULL;
        return -1;
    }
    return 0;
}

void dc_grid_free_planes(dc_grid_t *g) {
    free(g->y); free(g->cb); free(g->cr);
    g->y = g->cb = g->cr = NULL;
}

/* Filter one macroblock's chroma planes using the luma-derived strengths. */
static void dc_filter_chroma_mb(dc_grid_t *g, int mx, int my,
                                const int v_outer[4],
                                const int v_inner[4][4],
                                const int h_outer[4],
                                const int h_inner[4][4],
                                const dc_thr_t *thr_left,
                                const dc_thr_t *thr_top,
                                const dc_thr_t *thr_inner) {
    dc_plane_t cb = { g->cb, g->mw * 8 };
    dc_plane_t cr = { g->cr, g->mw * 8 };
    int hh;

    for (hh = 0; hh < 2; ++hh) {
        int Yc = my * 8 + 4 * hh;      /* chroma boundary row for this half */
        int b0 = 2 * hh;               /* luma band of the top chroma pair  */
        dc_plane_t *planes[2] = { &cb, &cr };
        int pi;

        for (pi = 0; pi < 2; ++pi) {
            dc_plane_t *pl = planes[pi];

            /* Vertical edges, rows of this chroma half (two 2-row calls). */
            if (v_outer[b0])
                dc_chroma_ver(pl, mx * 8, Yc, v_outer[b0], thr_left);
            if (v_outer[b0 + 1])
                dc_chroma_ver(pl, mx * 8, Yc + 2, v_outer[b0 + 1],
                              thr_left);
            if (v_inner[b0][2])
                dc_chroma_ver(pl, mx * 8 + 4, Yc, v_inner[b0][2],
                              thr_inner);
            if (v_inner[b0 + 1][2])
                dc_chroma_ver(pl, mx * 8 + 4, Yc + 2,
                              v_inner[b0 + 1][2], thr_inner);

            /* Horizontal edge at Yc: four 2-column segments. The first
             * chroma half carries the MB top outer edge (luma band 0); the
             * second carries the MB middle edge (luma band 2). */
            {
                const dc_thr_t *thr = (hh == 0) ? thr_top : thr_inner;
                int a;
                for (a = 0; a < 4; ++a) {
                    int bs = (hh == 0) ? h_outer[a] : h_inner[2][a];
                    if (bs)
                        dc_chroma_hor(pl, Yc, mx * 8 + 2 * a, bs, thr);
                }
            }
        }
    }
}

void dc_reference_filter(dc_grid_t *g) {
    dc_plane_t yp = { g->y, g->mw * 16 };
    int my, mx;

    for (my = 0; my < g->mh; ++my) {
        for (mx = 0; mx < g->mw; ++mx) {
            const dc_mb_t *m = &g->mb[my][mx];
            const dc_mb_t *ml = (mx > 0) ? &g->mb[my][mx - 1] : NULL;
            const dc_mb_t *mt = (my > 0) ? &g->mb[my - 1][mx] : NULL;

            int filter_inner = (m->idc != 1);
            int filter_left = 0;
            int filter_top = 0;
            if (filter_inner && ml) {
                if (m->idc != 2 || m->slice_id == ml->slice_id)
                    filter_left = 1;
            }
            if (filter_inner && mt) {
                if (m->idc != 2 || m->slice_id == mt->slice_id)
                    filter_top = 1;
            }

            /* Strength grid in natural 4x4 coordinates.
             * v_outer[b]: MB left outer vertical edge, luma band b.
             * v_inner[b][j]: inner vertical edge at local x = 4j,
             *                 j = 1..3 (index 0 unused).
             * h_outer[a]: MB top outer horizontal edge, segment a.
             * h_inner[b][a]: inner horizontal edge at local y = 4b,
             *                 b = 1..3 (index 0 unused). */
            int v_outer[4] = {0,0,0,0};
            int v_inner[4][4];
            int h_outer[4] = {0,0,0,0};
            int h_inner[4][4];
            int b, a, j;
            for (b = 0; b < 4; ++b)
                for (j = 0; j < 4; ++j) {
                    v_inner[b][j] = 0;
                    h_inner[b][j] = 0;
                }

            if (filter_left) {
                for (b = 0; b < 4; ++b)
                    v_outer[b] = dc_segment_bs(
                        m, b * 4 + 0, ml, b * 4 + 3, 1);
            }
            if (filter_top) {
                for (a = 0; a < 4; ++a)
                    h_outer[a] = dc_segment_bs(
                        m, a, mt, 12 + a, 1);
            }
            if (filter_inner) {
                for (b = 0; b < 4; ++b) {
                    for (j = 1; j < 4; ++j)
                        v_inner[b][j] = dc_segment_bs(
                            m, b * 4 + (j - 1), m, b * 4 + j, 0);
                }
                for (b = 1; b < 4; ++b) {
                    for (a = 0; a < 4; ++a)
                        h_inner[b][a] = dc_segment_bs(
                            m, (b - 1) * 4 + a, m, b * 4 + a, 0);
                }
            }

            /* Threshold contexts. */
            dc_thr_t thr_y_in, thr_y_left, thr_y_top;
            dc_thr_t thr_c_in, thr_c_left, thr_c_top;
            dc_thr_luma_inner(m, &thr_y_in);
            dc_thr_chroma_inner(m, &thr_c_in);
            if (filter_left)
                dc_thr_luma_outer(m, ml, &thr_y_left);
            else
                thr_y_left = thr_y_in;
            if (filter_top)
                dc_thr_luma_outer(m, mt, &thr_y_top);
            else
                thr_y_top = thr_y_in;
            if (filter_left)
                dc_thr_chroma_outer(m, ml, &thr_c_left);
            else
                thr_c_left = thr_c_in;
            if (filter_top)
                dc_thr_chroma_outer(m, mt, &thr_c_top);
            else
                thr_c_top = thr_c_in;

            /* ---- Luma: four bands, vertical edges first, then horizontal.
             * This is the ordered submission that makes a horizontal edge
             * read pixels just written by the vertical passes of the same
             * band (and by earlier bands / earlier macroblocks). ---- */
            for (b = 0; b < 4; ++b) {
                int y0 = my * 16 + 4 * b;

                for (j = 0; j < 4; ++j) {
                    int E = mx * 16 + 4 * j;
                    int bs = (j == 0) ? v_outer[b] : v_inner[b][j];
                    const dc_thr_t *thr =
                        (j == 0) ? &thr_y_left : &thr_y_in;
                    if (bs)
                        dc_luma_ver(&yp, E, y0, bs, thr);
                }

                {
                    int Y = my * 16 + 4 * b;
                    const dc_thr_t *thr =
                        (b == 0) ? &thr_y_top : &thr_y_in;
                    for (a = 0; a < 4; ++a) {
                        int bs = (b == 0) ? h_outer[a] : h_inner[b][a];
                        if (bs)
                            dc_luma_hor(&yp, Y, mx * 16 + 4 * a, bs, thr);
                    }
                }
            }

            /* ---- Chroma (Cb then Cr), two halves, same order. ---- */
            dc_filter_chroma_mb(g, mx, my, v_outer, v_inner, h_outer,
                               h_inner, &thr_c_left, &thr_c_top,
                               &thr_c_in);
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Comparison                                                               */
/* ----------------------------------------------------------------------- */

int dc_first_diff(const uint8_t *a, const uint8_t *b, int stride, int height,
                  int *x, int *y, unsigned *va, unsigned *vb) {
    int yy, xx;
    for (yy = 0; yy < height; ++yy) {
        for (xx = 0; xx < stride; ++xx) {
            size_t i = (size_t)yy * stride + xx;
            if (a[i] != b[i]) {
                if (x) *x = xx;
                if (y) *y = yy;
                if (va) *va = a[i];
                if (vb) *vb = b[i];
                return 1;
            }
        }
    }
    return 0;
}
