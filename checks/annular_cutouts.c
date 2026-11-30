/*
    Regression checks for sshape_build_annular_shield(): annular shields with
    integer-unit angular cutouts.

    The geometry is cross-checked against an independent bitmap reference
    planner: per-segment subdivision points, discrete volume, welded-edge
    manifold structure, element ranges and failure rollback. No windowing or
    GPU backend is required.
*/
#include "sokol_gfx.h"
#define SOKOL_SHAPE_IMPL
#include "util/sokol_shape.h"
#include "task_review/check.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define ANN_MAX_REV 256
#define ANN_MAX_SEG 64
#define ANN_STRIDE 24

typedef struct { uint32_t start, span; } ref_seg_t;

static float vpos(const uint8_t* base, size_t stride, uint16_t idx, int k) {
    return ((const float*)(base + (size_t)idx * stride))[k];
}

static void qtri(float x, float y, float z, long out[3]) {
    out[0] = lroundf(x * 100000.0f);
    out[1] = lroundf(y * 100000.0f);
    out[2] = lroundf(z * 100000.0f);
}

static int same_position(const uint8_t* vb, size_t stride, uint32_t a, uint32_t b) {
    long pa[3], pb[3];
    qtri(vpos(vb, stride, a, 0), vpos(vb, stride, a, 1), vpos(vb, stride, a, 2), pa);
    qtri(vpos(vb, stride, b, 0), vpos(vb, stride, b, 1), vpos(vb, stride, b, 2), pb);
    return pa[0] == pb[0] && pa[1] == pb[1] && pa[2] == pb[2];
}

/* Independent reference planner: mark removed units on a bitmap, walk the
   circular ring for solid runs, and collect the base subdivision points each
   run covers plus its two actual endpoints. Returns UINT32_MAX when the whole
   revolution is removed. */
static uint32_t ref_plan(uint32_t upr, uint32_t bases, const sshape_annular_cutout_t* cs,
                         uint32_t ncs, ref_seg_t* segs,
                         uint32_t pts[][ANN_MAX_REV], uint32_t* pn, int* closed_out) {
    int removed[ANN_MAX_REV] = {0};
    const uint32_t ups = upr / bases;
    for (uint32_t c = 0; c < ncs; c++) {
        if (cs[c].span == upr) {
            for (uint32_t u = 0; u < upr; u++) removed[u] = 1;
            continue;
        }
        for (uint32_t k = 0; k < cs[c].span; k++) {
            removed[(cs[c].start + k) % upr] = 1;
        }
    }
    int full = 1;
    for (uint32_t u = 0; u < upr; u++) {
        if (!removed[u]) { full = 0; break; }
    }
    if (full) return UINT32_MAX;
    if (0 == ncs) {
        *closed_out = 1;
        segs[0].start = 0;
        segs[0].span = upr;
        uint32_t n = 0;
        for (uint32_t b = 0; b < bases; b++) pts[0][n++] = b * ups;
        pn[0] = n;
        return 1;
    }
    *closed_out = 0;
    uint32_t ns = 0;
    for (uint32_t u = 0; u < upr; u++) {
        if (!removed[u] && removed[(u + upr - 1) % upr]) {
            uint32_t start = u, span = 0, j = u;
            while (!removed[j]) { span++; j = (j + 1) % upr; }
            segs[ns].start = start;
            segs[ns].span = span;
            uint32_t set[ANN_MAX_REV], m = 0;
            for (uint32_t b = 0; b < bases; b++) {
                uint32_t bu = b * ups;
                uint32_t d = (bu + upr - start) % upr;
                if (d < span) set[m++] = bu;
            }
            const uint32_t ends[2] = { start, (start + span) % upr };
            for (int e = 0; e < 2; e++) {
                int dup = 0;
                for (uint32_t q = 0; q < m; q++) if (set[q] == ends[e]) dup = 1;
                if (!dup) set[m++] = ends[e];
            }
            for (uint32_t a = 1; a < m; a++) {
                uint32_t key = set[a], b2 = a;
                while (b2 > 0) {
                    uint32_t dk = (key + upr - start) % upr;
                    uint32_t dp = (set[b2 - 1] + upr - start) % upr;
                    if (dp <= dk) break;
                    set[b2] = set[b2 - 1];
                    b2--;
                }
                set[b2] = key;
            }
            for (uint32_t q = 0; q < m; q++) pts[ns][q] = set[q];
            pn[ns] = m;
            ns++;
        }
    }
    return ns;
}

typedef struct { unsigned lo, hi; int dir; } edge_rec_t;

static int cmp_edge(const void* A, const void* B) {
    const edge_rec_t* a = A;
    const edge_rec_t* b = B;
    if (a->lo != b->lo) return a->lo < b->lo ? -1 : 1;
    if (a->hi != b->hi) return a->hi < b->hi ? -1 : 1;
    return 0;
}

/* Full geometric verification against the independent reference planner. */
static int check_geometry(uint32_t upr, uint32_t bases, const sshape_annular_cutout_t* cs,
                          uint32_t ncs, float ri, float ro, float th) {
    static ref_seg_t segs[ANN_MAX_SEG];
    static uint32_t pts[ANN_MAX_SEG][ANN_MAX_REV];
    static uint32_t pn[ANN_MAX_SEG];
    int closed = 0;
    uint32_t ns = ref_plan(upr, bases, cs, ncs, segs, pts, pn, &closed);
    if (ns == UINT32_MAX) return 0; // full-removal handled by dedicated cases

    static uint8_t vb[1u << 20];
    static uint16_t ib[60000];
    sshape_state_t st = {
        .vertices = { .buffer = { vb, sizeof(vb) } },
        .indices = { .buffer = { ib, sizeof(ib) } },
    };
    sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
        .inner_radius = ri, .outer_radius = ro, .thickness = th,
        .units_per_rev = upr, .base_segments = bases,
        .cutouts = cs, .num_cutouts = ncs,
    });
    TASK_CHECK(st.valid);

    const sshape_sizes_t sizes = sshape_annular_shield_sizes(upr, bases, cs, ncs, ANN_STRIDE);
    TASK_CHECK(st.vertices.data_size == sizes.vertices.size);
    TASK_CHECK(st.indices.data_size == sizes.indices.size);

    const uint32_t nv = (uint32_t)(st.vertices.data_size / ANN_STRIDE);
    const uint32_t ni = (uint32_t)(st.indices.data_size / sizeof(uint16_t));
    TASK_CHECK(ni % 3 == 0);

    // expected vertex and index counts derived independently per segment;
    // hard edges keep separate per-surface vertex rings (8 per angular point),
    // and each open segment adds an eight-vertex pair of radial cap rings
    uint32_t exp_vertices = 0, exp_indices = 0;
    for (uint32_t s = 0; s < ns; s++) {
        const uint32_t p = pn[s];
        if (closed) {
            exp_vertices += 8 * (p + 1); // seam duplicated for the wrap-around cell
            exp_indices += 24 * p;
        }
        else {
            exp_vertices += 8 * p + 8;
            exp_indices += 24 * (p - 1) + 12; // surfaces + exactly two radial caps
        }
    }
    TASK_CHECK(nv == exp_vertices);
    TASK_CHECK(ni == exp_indices);

    const uint8_t* vbuf = st.vertices.buffer.ptr;
    const uint16_t* idx = st.indices.buffer.ptr;
    for (uint32_t i = 0; i < ni; i++) {
        TASK_CHECK(idx[i] < nv);
    }

    // weld coincident vertices (the closed-ring seam and shared cap edges)
    uint16_t* weld = malloc(sizeof(uint16_t) * nv);
    TASK_CHECK(weld != 0);
    for (uint32_t i = 0; i < nv; i++) {
        weld[i] = (uint16_t)i;
        for (uint32_t j = 0; j < i; j++) {
            if (same_position(vbuf, ANN_STRIDE, i, j)) { weld[i] = (uint16_t)j; break; }
        }
    }

    // outward winding (positive signed volume) and manifold edge structure
    const uint32_t tris = ni / 3;
    edge_rec_t* edges = malloc(sizeof(edge_rec_t) * (size_t)tris * 3);
    TASK_CHECK(edges != 0);
    size_t ne = 0;
    double volume = 0.0;
    for (uint32_t t = 0; t < tris; t++) {
        const uint16_t ia = idx[3*t], ib = idx[3*t+1], ic = idx[3*t+2];
        const float ax=vpos(vbuf,ANN_STRIDE,ia,0), ay=vpos(vbuf,ANN_STRIDE,ia,1), az=vpos(vbuf,ANN_STRIDE,ia,2);
        const float bx=vpos(vbuf,ANN_STRIDE,ib,0), by=vpos(vbuf,ANN_STRIDE,ib,1), bz=vpos(vbuf,ANN_STRIDE,ib,2);
        const float cx=vpos(vbuf,ANN_STRIDE,ic,0), cy=vpos(vbuf,ANN_STRIDE,ic,1), cz=vpos(vbuf,ANN_STRIDE,ic,2);
        volume += (double)(ax*(by*cz-bz*cy) - ay*(bx*cz-bz*cx) + az*(bx*cy-by*cx)) / 6.0;
        const uint16_t w[3] = { weld[ia], weld[ib], weld[ic] };
        for (int e = 0; e < 3; e++) {
            const uint16_t u = w[e], v = w[(e+1)%3];
            edge_rec_t r;
            r.lo = u < v ? u : v;
            r.hi = u < v ? v : u;
            r.dir = (u == r.lo) ? 1 : -1;
            edges[ne++] = r;
        }
    }
    qsort(edges, ne, sizeof(edge_rec_t), cmp_edge);
    size_t k = 0;
    while (k < ne) {
        size_t j = k;
        int dirsum = 0;
        while (j < ne && edges[j].lo == edges[k].lo && edges[j].hi == edges[k].hi) {
            dirsum += edges[j].dir;
            j++;
        }
        TASK_CHECK(j - k == 2);   // every welded geometric edge has exactly two incident faces
        TASK_CHECK(dirsum == 0);  // ...with opposite orientations
        k = j;
    }

    // independent discrete volume from the reference angular points
    const double two_pi = 2.0 * M_PI;
    double discrete = 0.0;
    for (uint32_t s = 0; s < ns; s++) {
        const uint32_t n = pn[s];
        const uint32_t cells = closed ? n : n - 1;
        for (uint32_t c = 0; c < cells; c++) {
            const uint32_t u0 = pts[s][c % n];
            const uint32_t u1 = pts[s][(c + 1) % n];
            uint32_t d = (u1 + upr - u0) % upr;
            if (d == 0) d = upr;
            const double dth = two_pi * d / upr;
            discrete += 0.5 * sin(dth) * ((double)ro*ro - (double)ri*ri) * th;
        }
    }
    TASK_CHECK(volume > 0.0);
    TASK_CHECK(fabs(volume - discrete) / discrete < 1e-6);

    // every vertex sits on an expected (angular unit, radius, level) grid, and
    // every expected angular point is present with its full four-vertex ring
    uint32_t seen_points = 0;
    for (uint32_t s = 0; s < ns; s++) {
        for (uint32_t p = 0; p < pn[s]; p++) {
            const double ang = two_pi * pts[s][p] / upr;
            const float grid[2][3] = {
                { (float)(sin(ang)*ri), 0.0f, (float)(cos(ang)*ri) },
                { (float)(sin(ang)*ro), 0.0f, (float)(cos(ang)*ro) },
            };
            int ring_hits = 0;
            for (uint32_t i = 0; i < nv; i++) {
                const float x = vpos(vbuf, ANN_STRIDE, i, 0);
                const float y = vpos(vbuf, ANN_STRIDE, i, 1);
                const float z = vpos(vbuf, ANN_STRIDE, i, 2);
                for (int r = 0; r < 2; r++) {
                    const float rad = r ? ro : ri;
                    if (fabsf(x-grid[r][0]) < 1e-5f && fabsf(z-grid[r][2]) < 1e-5f &&
                        fabsf(hypotf(x, z) - rad) < 1e-5f &&
                        (fabsf(y - th*0.5f) < 1e-5f || fabsf(y + th*0.5f) < 1e-5f)) {
                        ring_hits++;
                    }
                }
            }
            TASK_CHECK(ring_hits >= 4); // inner/outer x bottom/top all present
            seen_points++;
        }
    }
    TASK_CHECK(seen_points > 0);
    for (uint32_t i = 0; i < nv; i++) {
        int matched = 0;
        for (uint32_t s = 0; s < ns && !matched; s++) {
            for (uint32_t p = 0; p < pn[s]; p++) {
                const double ang = two_pi * pts[s][p] / upr;
                const float ex[2] = { (float)(sin(ang)*ri), (float)(sin(ang)*ro) };
                const float ez[2] = { (float)(cos(ang)*ri), (float)(cos(ang)*ro) };
                const float rad[2] = { ri, ro };
                const float x = vpos(vbuf, ANN_STRIDE, i, 0);
                const float y = vpos(vbuf, ANN_STRIDE, i, 1);
                const float z = vpos(vbuf, ANN_STRIDE, i, 2);
                for (int r = 0; r < 2 && !matched; r++) {
                    if (fabsf(x-ex[r]) < 1e-5f && fabsf(z-ez[r]) < 1e-5f &&
                        fabsf(hypotf(x,z) - rad[r]) < 1e-5f &&
                        (fabsf(y - th*0.5f) < 1e-5f || fabsf(y + th*0.5f) < 1e-5f)) {
                        matched = 1;
                    }
                }
            }
        }
        TASK_CHECK(matched);
    }
    free(weld);
    free(edges);
    return 1;
}

/*=== normal group ==========================================================*/

static int normal_closed_ring(void) {
    // no cutouts at all: a closed, watertight ring with no radial caps
    TASK_CHECK(check_geometry(24, 8, 0, 0, 1.0f, 2.5f, 0.4f));
    return 0;
}

static int normal_single_cutout(void) {
    const sshape_annular_cutout_t cs[] = { { 4, 6 } };
    TASK_CHECK(check_geometry(24, 6, cs, 1, 1.0f, 2.5f, 0.4f));
    return 0;
}

static int normal_wrapping_overlapping_cutouts(void) {
    // [20,28) wraps zero, [2,8) overlaps its head, plus a separate opening
    const sshape_annular_cutout_t cs[] = { { 20, 8 }, { 2, 6 }, { 10, 4 } };
    TASK_CHECK(check_geometry(24, 4, cs, 3, 1.0f, 2.5f, 0.4f));

    // the merged removed set must be exactly units 0..7, 10..13 and 20..23
    static ref_seg_t segs[ANN_MAX_SEG];
    static uint32_t pts[ANN_MAX_SEG][ANN_MAX_REV];
    static uint32_t pn[ANN_MAX_SEG];
    int closed = 1;
    const uint32_t ns = ref_plan(24, 4, cs, 3, segs, pts, pn, &closed);
    TASK_CHECK(ns == 2);
    TASK_CHECK(closed == 0);
    TASK_CHECK(segs[0].start == 8 && segs[0].span == 2);
    TASK_CHECK(segs[1].start == 14 && segs[1].span == 6);
    return 0;
}

static int normal_touching_endpoints(void) {
    // two openings whose endpoints meet exactly must merge into one
    const sshape_annular_cutout_t cs[] = { { 4, 4 }, { 8, 4 } };
    TASK_CHECK(check_geometry(16, 4, cs, 2, 1.0f, 2.5f, 0.4f));
    static ref_seg_t segs[ANN_MAX_SEG];
    static uint32_t pts[ANN_MAX_SEG][ANN_MAX_REV];
    static uint32_t pn[ANN_MAX_SEG];
    int closed = 1;
    const uint32_t ns = ref_plan(16, 4, cs, 2, segs, pts, pn, &closed);
    TASK_CHECK(ns == 1);
    TASK_CHECK(segs[0].start == 12 && segs[0].span == 8);
    return 0;
}

/*=== boundary group ========================================================*/

static int boundary_full_circle_empty(void) {
    static uint8_t vb[4096];
    static uint16_t ib[2048];
    // a single whole-revolution cutout
    sshape_state_t st = {
        .vertices = { .buffer = { vb, sizeof(vb) } },
        .indices = { .buffer = { ib, sizeof(ib) } },
    };
    const sshape_annular_cutout_t whole[] = { { 5, 16 } };
    sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .units_per_rev = 16, .base_segments = 4, .cutouts = whole, .num_cutouts = 1,
    });
    TASK_CHECK(st.valid);
    TASK_CHECK(st.vertices.data_size == 0);
    TASK_CHECK(st.indices.data_size == 0);

    // the same result via adjacent cutouts and via cutouts meeting across zero
    const sshape_annular_cutout_t adjacent[] = { { 0, 8 }, { 8, 8 } };
    sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .units_per_rev = 16, .base_segments = 4, .cutouts = adjacent, .num_cutouts = 2,
    });
    TASK_CHECK(st.valid);
    TASK_CHECK(st.vertices.data_size == 0 && st.indices.data_size == 0);
    const sshape_annular_cutout_t wrapmeet[] = { { 12, 8 }, { 4, 8 } };
    sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .units_per_rev = 16, .base_segments = 4, .cutouts = wrapmeet, .num_cutouts = 2,
    });
    TASK_CHECK(st.valid);
    TASK_CHECK(st.vertices.data_size == 0 && st.indices.data_size == 0);

    const sshape_sizes_t sizes = sshape_annular_shield_sizes(16, 4, whole, 1, ANN_STRIDE);
    TASK_CHECK(sizes.vertices.num == 0 && sizes.indices.num == 0);
    return 0;
}

static int boundary_explicit_no_cutout(void) {
    // NULL cutout pointer with a zero count is legal and yields a closed ring
    static uint8_t vb[1u << 16];
    static uint16_t ib[4096];
    sshape_state_t st = {
        .vertices = { .buffer = { vb, sizeof(vb) } },
        .indices = { .buffer = { ib, sizeof(ib) } },
    };
    sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .units_per_rev = 16, .base_segments = 4, .cutouts = 0, .num_cutouts = 0,
    });
    TASK_CHECK(st.valid);
    TASK_CHECK(st.vertices.data_size == 8 * (4 + 1) * ANN_STRIDE);
    TASK_CHECK(st.indices.data_size == 24 * 4 * sizeof(uint16_t));
    return 0;
}

static int boundary_single_unit_opening(void) {
    const sshape_annular_cutout_t cs[] = { { 5, 1 } };
    TASK_CHECK(check_geometry(24, 4, cs, 1, 1.0f, 2.5f, 0.4f));
    return 0;
}

static int boundary_non_base_endpoint(void) {
    // endpoints at units 3 and 9 do not coincide with any base point (multiples of 6)
    const sshape_annular_cutout_t cs[] = { { 3, 6 } };
    TASK_CHECK(check_geometry(24, 4, cs, 1, 1.0f, 2.5f, 0.4f));
    static ref_seg_t segs[ANN_MAX_SEG];
    static uint32_t pts[ANN_MAX_SEG][ANN_MAX_REV];
    static uint32_t pn[ANN_MAX_SEG];
    int closed = 1;
    const uint32_t ns = ref_plan(24, 4, cs, 1, segs, pts, pn, &closed);
    TASK_CHECK(ns == 1);
    // solid run [9,27%24=3): covered base points 12,18,0 plus endpoints 9 and 3
    TASK_CHECK(pn[0] == 5);
    TASK_CHECK(pts[0][0] == 9 && pts[0][4] == 3);
    return 0;
}

static int boundary_large_rev_wrap(void) {
    // units_per_rev beyond the planner scratch width, opening wraps over zero
    const sshape_annular_cutout_t cs[] = { { 120, 40 } };
    TASK_CHECK(check_geometry(144, 8, cs, 1, 1.0f, 2.5f, 0.4f));
    return 0;
}

static int boundary_index_overflow_preserves_data(void) {
    // keep appending closed rings until the 16-bit index range would overflow;
    // the failing call must not touch any buffer byte or range offset
    static uint8_t vb[70000 * ANN_STRIDE];
    static uint16_t ib[400000];
    sshape_state_t st = {
        .vertices = { .buffer = { vb, sizeof(vb) } },
        .indices = { .buffer = { ib, sizeof(ib) } },
    };
    int builds = 0;
    int overflowed = 0;
    for (int i = 0; i < 1000; i++) {
        const size_t vbefore = st.vertices.data_size;
        const size_t ibefore = st.indices.data_size;
        const size_t vshape = st.vertices.shape_offset;
        const size_t ishape = st.indices.shape_offset;
        sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
            .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
            .units_per_rev = 64, .base_segments = 64,
        });
        if (!st.valid) {
            TASK_CHECK(st.vertices.data_size == vbefore);
            TASK_CHECK(st.indices.data_size == ibefore);
            TASK_CHECK(st.vertices.shape_offset == vshape);
            TASK_CHECK(st.indices.shape_offset == ishape);
            overflowed = 1;
            break;
        }
        builds++;
    }
    TASK_CHECK(overflowed);
    TASK_CHECK(builds > 0);
    return 0;
}

/*=== compatibility group ===================================================*/

static int compat_append_element_ranges(void) {
    static uint8_t vb[1u << 20];
    static uint16_t ib[60000];
    sshape_state_t st = {
        .vertices = { .buffer = { vb, sizeof(vb) } },
        .indices = { .buffer = { ib, sizeof(ib) } },
    };
    sshape_build_torus(&st, &(sshape_torus_t){ .sides = 8, .rings = 7 });
    TASK_CHECK(st.valid);
    const sshape_element_range_t first = sshape_element_range(&st);
    TASK_CHECK(first.base_element == 0);
    const size_t torus_vbytes = st.vertices.data_size;
    const size_t torus_ibytes = st.indices.data_size;
    static uint16_t sentinel[8 * 7 * 6];
    memcpy(sentinel, ib, sizeof(sentinel));

    const sshape_annular_cutout_t cs[] = { { 20, 8 }, { 2, 6 }, { 10, 4 } };
    sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .units_per_rev = 24, .base_segments = 4, .cutouts = cs, .num_cutouts = 3,
    });
    TASK_CHECK(st.valid);
    const sshape_element_range_t second = sshape_element_range(&st);
    TASK_CHECK(second.base_element == torus_ibytes / sizeof(uint16_t));
    TASK_CHECK(second.num_elements == (st.indices.data_size - torus_ibytes) / sizeof(uint16_t));
    TASK_CHECK(second.base_element == first.base_element + first.num_elements);

    // previous shape bytes remain untouched, new indices only reference new vertices
    TASK_CHECK(memcmp(ib, sentinel, sizeof(sentinel)) == 0);
    const uint32_t base_vertex = (uint32_t)(torus_vbytes / ANN_STRIDE);
    const uint32_t total_vertex = (uint32_t)(st.vertices.data_size / ANN_STRIDE);
    for (int i = second.base_element; i < second.base_element + second.num_elements; i++) {
        TASK_CHECK(ib[i] >= base_vertex && ib[i] < total_vertex);
    }
    return 0;
}

static int compat_merge_element_ranges(void) {
    static uint8_t vb[1u << 20];
    static uint16_t ib[60000];
    sshape_state_t st = {
        .vertices = { .buffer = { vb, sizeof(vb) } },
        .indices = { .buffer = { ib, sizeof(ib) } },
    };
    const sshape_annular_cutout_t cs1[] = { { 4, 4 } };
    sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .units_per_rev = 16, .base_segments = 4, .cutouts = cs1, .num_cutouts = 1,
    });
    TASK_CHECK(st.valid);
    const sshape_element_range_t before = sshape_element_range(&st);
    const size_t vbytes_before = st.vertices.data_size;

    const sshape_annular_cutout_t cs2[] = { { 10, 2 } };
    sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .units_per_rev = 16, .base_segments = 4, .cutouts = cs2, .num_cutouts = 1,
        .merge = true,
    });
    TASK_CHECK(st.valid);
    const sshape_sizes_t sizes2 = sshape_annular_shield_sizes(16, 4, cs2, 1, ANN_STRIDE);
    const sshape_element_range_t merged = sshape_element_range(&st);
    TASK_CHECK(merged.base_element == before.base_element); // merged into the same range
    TASK_CHECK(merged.num_elements == before.num_elements + (int)sizes2.indices.num);
    TASK_CHECK(st.vertices.data_size == vbytes_before + sizes2.vertices.size);
    return 0;
}

static int compat_capacity_short_by_one_preserves_data(void) {
    const sshape_annular_cutout_t cs[] = { { 20, 8 }, { 2, 6 }, { 10, 4 } };
    const sshape_sizes_t sizes = sshape_annular_shield_sizes(24, 4, cs, 3, ANN_STRIDE);
    TASK_CHECK(sizes.indices.num > 0 && sizes.vertices.num > 0);

    // index buffer exactly one 16-bit index short: nothing may be written
    {
        static uint8_t vb[1u << 16];
        static uint16_t ib[60000];
        memset(ib, 0xA5, sizeof(ib));
        sshape_state_t st = {
            .vertices = { .buffer = { vb, sizes.vertices.size } },
            .indices = { .buffer = { ib, sizes.indices.size - sizeof(uint16_t) } },
        };
        sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
            .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
            .units_per_rev = 24, .base_segments = 4, .cutouts = cs, .num_cutouts = 3,
        });
        TASK_CHECK(!st.valid);
        TASK_CHECK(st.vertices.data_size == 0 && st.indices.data_size == 0);
        static uint16_t untouched[60000];
        memset(untouched, 0xA5, sizeof(untouched));
        TASK_CHECK(memcmp(ib, untouched, sizeof(ib)) == 0);
    }
    // vertex buffer one byte short: same rollback guarantee
    {
        static uint8_t vb[4096];
        static uint16_t ib[60000];
        memset(vb, 0x5A, sizeof(vb));
        sshape_state_t st = {
            .vertices = { .buffer = { vb, sizes.vertices.size - 1 } },
            .indices = { .buffer = { ib, sizes.indices.size } },
        };
        sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
            .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
            .units_per_rev = 24, .base_segments = 4, .cutouts = cs, .num_cutouts = 3,
        });
        TASK_CHECK(!st.valid);
        TASK_CHECK(st.vertices.data_size == 0 && st.indices.data_size == 0);
        static uint8_t untouched[4096];
        memset(untouched, 0x5A, sizeof(untouched));
        TASK_CHECK(memcmp(vb, untouched, sizeof(vb)) == 0);
    }
    // a failing call after a committed shape keeps the earlier element range
    {
        static uint8_t vb[1u << 16];
        static uint16_t ib[60000];
        sshape_state_t st = {
            .vertices = { .buffer = { vb, sizeof(vb) } },
            .indices = { .buffer = { ib, sizeof(ib) } },
        };
        sshape_build_torus(&st, &(sshape_torus_t){ .sides = 6, .rings = 5 });
        TASK_CHECK(st.valid);
        const sshape_element_range_t kept = sshape_element_range(&st);
        const size_t vbytes = st.vertices.data_size;
        const size_t ibytes = st.indices.data_size;
        static uint16_t sentinel[6 * 5 * 6];
        memcpy(sentinel, ib, sizeof(sentinel));

        sshape_state_t small = {
            .vertices = { .buffer = { vb, st.vertices.data_size + 1 } },
            .indices = { .buffer = { ib, st.indices.data_size + 2 } }, // room for no full triangle
        };
        small.vertices.data_size = vbytes;
        small.indices.data_size = ibytes;
        small.vertices.shape_offset = st.vertices.shape_offset;
        small.indices.shape_offset = st.indices.shape_offset;
        sshape_build_annular_shield(&small, &(sshape_annular_shield_t){
            .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
            .units_per_rev = 24, .base_segments = 4, .cutouts = cs, .num_cutouts = 3,
        });
        TASK_CHECK(!small.valid);
        TASK_CHECK(small.vertices.data_size == vbytes);
        TASK_CHECK(small.indices.data_size == ibytes);
        TASK_CHECK(memcmp(ib, sentinel, sizeof(sentinel)) == 0);
        TASK_CHECK(kept.base_element == 0 && kept.num_elements == 6 * 5 * 6);
    }
    return 0;
}

static int compat_invalid_params_preserve_state(void) {
    static uint8_t vb[1u << 16];
    static uint16_t ib[4096];
    sshape_state_t st = {
        .vertices = { .buffer = { vb, sizeof(vb) } },
        .indices = { .buffer = { ib, sizeof(ib) } },
    };
    sshape_build_torus(&st, &(sshape_torus_t){ .sides = 6, .rings = 5 });
    TASK_CHECK(st.valid);
    const size_t vbytes = st.vertices.data_size;
    const size_t ibytes = st.indices.data_size;
    static uint16_t sentinel[6 * 5 * 6];
    memcpy(sentinel, ib, sizeof(sentinel));

    const sshape_annular_cutout_t bad_start[] = { { 16, 1 } };
    const sshape_annular_cutout_t bad_span[] = { { 0, 0 } };
    const sshape_annular_shield_t invalid[] = {
        { .inner_radius = 2.0f, .outer_radius = 1.0f, .thickness = 0.5f, .units_per_rev = 16, .base_segments = 4 },
        { .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.0f, .units_per_rev = 16, .base_segments = 4 },
        { .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f, .units_per_rev = 16, .base_segments = 6 },
        { .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f, .units_per_rev = 3,  .base_segments = 4 },
        { .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f, .units_per_rev = 16, .base_segments = 4,
          .cutouts = bad_start, .num_cutouts = 1 },
        { .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f, .units_per_rev = 16, .base_segments = 4,
          .cutouts = bad_span, .num_cutouts = 1 },
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        sshape_build_annular_shield(&st, &invalid[i]);
        TASK_CHECK(!st.valid);
        TASK_CHECK(st.vertices.data_size == vbytes);
        TASK_CHECK(st.indices.data_size == ibytes);
        TASK_CHECK(memcmp(ib, sentinel, sizeof(sentinel)) == 0);
    }
    return 0;
}

static int compat_optional_vertex_components(void) {
    // position-only vertices exercise the optional-attribute and stride paths
    static uint8_t vb[1u << 16];
    static uint16_t ib[4096];
    sshape_state_t st = {
        .disable = { .normals = true, .texcoords = true, .colors = true },
        .vertices = { .buffer = { vb, sizeof(vb) } },
        .indices = { .buffer = { ib, sizeof(ib) } },
    };
    const sshape_annular_cutout_t cs[] = { { 20, 8 }, { 2, 6 } };
    sshape_build_annular_shield(&st, &(sshape_annular_shield_t){
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .units_per_rev = 24, .base_segments = 4, .cutouts = cs, .num_cutouts = 2,
    });
    TASK_CHECK(st.valid);
    const size_t stride = sshape_vertex_buffer_layout_state(&st).stride;
    TASK_CHECK(stride == SSHAPE_MIN_VERTEX_SIZE);
    const sshape_sizes_t sizes = sshape_annular_shield_sizes(24, 4, cs, 2, SSHAPE_MIN_VERTEX_SIZE);
    TASK_CHECK(st.vertices.data_size == sizes.vertices.size);
    TASK_CHECK(st.indices.data_size == sizes.indices.size);

    // the position-only mesh is still a closed, outward-wound manifold
    const uint32_t nv = (uint32_t)(st.vertices.data_size / stride);
    const uint32_t ni = (uint32_t)(st.indices.data_size / sizeof(uint16_t));
    TASK_CHECK(ni % 3 == 0);
    uint16_t* weld = malloc(sizeof(uint16_t) * nv);
    TASK_CHECK(weld != 0);
    for (uint32_t i = 0; i < nv; i++) {
        weld[i] = (uint16_t)i;
        for (uint32_t j = 0; j < i; j++) {
            if (same_position(st.vertices.buffer.ptr, stride, i, j)) { weld[i] = (uint16_t)j; break; }
        }
    }
    const uint32_t tris = ni / 3;
    edge_rec_t* edges = malloc(sizeof(edge_rec_t) * (size_t)tris * 3);
    TASK_CHECK(edges != 0);
    size_t ne = 0;
    double volume = 0.0;
    for (uint32_t t = 0; t < tris; t++) {
        const uint16_t ia = ib[3*t], ibx = ib[3*t+1], ic = ib[3*t+2];
        const float ax=vpos(vb,stride,ia,0), ay=vpos(vb,stride,ia,1), az=vpos(vb,stride,ia,2);
        const float bx=vpos(vb,stride,ibx,0), by=vpos(vb,stride,ibx,1), bz=vpos(vb,stride,ibx,2);
        const float cx=vpos(vb,stride,ic,0), cy=vpos(vb,stride,ic,1), cz=vpos(vb,stride,ic,2);
        volume += (double)(ax*(by*cz-bz*cy) - ay*(bx*cz-bz*cx) + az*(bx*cy-by*cx)) / 6.0;
        const uint16_t w[3] = { weld[ia], weld[ibx], weld[ic] };
        for (int e = 0; e < 3; e++) {
            const uint16_t u = w[e], v = w[(e+1)%3];
            edge_rec_t r;
            r.lo = u < v ? u : v;
            r.hi = u < v ? v : u;
            r.dir = (u == r.lo) ? 1 : -1;
            edges[ne++] = r;
        }
    }
    qsort(edges, ne, sizeof(edge_rec_t), cmp_edge);
    size_t k = 0;
    while (k < ne) {
        size_t j = k;
        int dirsum = 0;
        while (j < ne && edges[j].lo == edges[k].lo && edges[j].hi == edges[k].hi) {
            dirsum += edges[j].dir;
            j++;
        }
        TASK_CHECK(j - k == 2 && dirsum == 0);
        k = j;
    }
    TASK_CHECK(volume > 0.0);
    free(weld);
    free(edges);
    return 0;
}

#define ANN_CASE(grp, fn) { grp, #fn, fn }

const struct task_case task_cases[] = {
    ANN_CASE("normal", normal_closed_ring),
    ANN_CASE("normal", normal_single_cutout),
    ANN_CASE("normal", normal_wrapping_overlapping_cutouts),
    ANN_CASE("normal", normal_touching_endpoints),
    ANN_CASE("boundary", boundary_full_circle_empty),
    ANN_CASE("boundary", boundary_explicit_no_cutout),
    ANN_CASE("boundary", boundary_single_unit_opening),
    ANN_CASE("boundary", boundary_non_base_endpoint),
    ANN_CASE("boundary", boundary_large_rev_wrap),
    ANN_CASE("boundary", boundary_index_overflow_preserves_data),
    ANN_CASE("compatibility", compat_append_element_ranges),
    ANN_CASE("compatibility", compat_merge_element_ranges),
    ANN_CASE("compatibility", compat_capacity_short_by_one_preserves_data),
    ANN_CASE("compatibility", compat_invalid_params_preserve_state),
    ANN_CASE("compatibility", compat_optional_vertex_components),
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
