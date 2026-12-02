/*
    annular_cutouts.c -- windowless regression checks for the annular shield
    shape with integer-unit angular cutouts in sokol_shape.h.

    The checks are registered through task_review/check.h and driven by
    task_review/driver.c (no main() in this file).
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

/*=== independent reference planning =======================================*/

typedef struct { uint32_t start, end; } ref_interval_t;

static int ref_interval_cmp(const void* a, const void* b) {
    const ref_interval_t* ia = (const ref_interval_t*)a;
    const ref_interval_t* ib = (const ref_interval_t*)b;
    if (ia->start < ib->start) return -1;
    if (ia->start > ib->start) return 1;
    if (ia->end > ib->end) return -1;
    if (ia->end < ib->end) return 1;
    return 0;
}

/* Independent merge of the cutout intervals on the circular ruler. */
static uint32_t ref_plan(uint32_t circle, const sshape_annular_cutout_t* cuts, uint32_t ncuts,
    ref_interval_t* merged, uint32_t* out_nm, ref_interval_t* solids)
{
    ref_interval_t raw[64];
    uint32_t nraw = 0;
    for (uint32_t i = 0; i < ncuts; i++) {
        raw[nraw].start = cuts[i].start;
        raw[nraw].end = cuts[i].start + cuts[i].span;
        nraw++;
        if (cuts[i].start + cuts[i].span > circle) {
            raw[nraw].start = 0;
            raw[nraw].end = cuts[i].start + cuts[i].span - circle;
            nraw++;
        }
    }
    qsort(raw, nraw, sizeof(ref_interval_t), ref_interval_cmp);
    uint32_t nm = 0;
    for (uint32_t i = 0; i < nraw; i++) {
        if ((nm == 0) || (raw[i].start > merged[nm - 1].end)) {
            merged[nm++] = raw[i];
        } else if (raw[i].end > merged[nm - 1].end) {
            merged[nm - 1].end = raw[i].end;
        }
    }
    *out_nm = nm;
    uint32_t ns = 0;
    uint32_t cursor = 0;
    for (uint32_t i = 0; i < nm; i++) {
        uint32_t e = merged[i].end < circle ? merged[i].end : circle;
        if (merged[i].start > cursor) {
            solids[ns].start = cursor;
            solids[ns].end = merged[i].start;
            ns++;
        }
        if (e > cursor) cursor = e;
    }
    if (cursor < circle) {
        solids[ns].start = cursor;
        solids[ns].end = circle;
        ns++;
    }
    return ns;
}

/* Expected angular sample points of one solid segment. */
static uint32_t ref_points(uint32_t circle, uint32_t base_slices,
    const ref_interval_t* seg, uint32_t* points)
{
    uint32_t step = circle / base_slices;
    uint32_t n = 0;
    for (uint32_t j = 0; j <= base_slices; j++) {
        uint32_t p = j * step;
        if (p >= seg->start && p <= seg->end) points[n++] = p;
    }
    uint32_t ends[2] = { seg->start, seg->end };
    for (int e = 0; e < 2; e++) {
        uint32_t p = ends[e];
        uint32_t pos = 0;
        while (pos < n && points[pos] < p) pos++;
        if (pos < n && points[pos] == p) continue;
        for (uint32_t q = n; q > pos; q--) points[q] = points[q - 1];
        points[pos] = p;
        n++;
    }
    return n;
}

typedef struct {
    uint32_t vertices;
    uint32_t indices;
    uint32_t solid_units;
    uint32_t segments;
    uint32_t caps;
} ref_mesh_t;

static ref_mesh_t ref_expected(uint32_t circle, uint32_t base_slices,
    const sshape_annular_cutout_t* cuts, uint32_t ncuts)
{
    ref_mesh_t out = { 0 };
    ref_interval_t merged[64];
    ref_interval_t solids[33];
    uint32_t points[40];
    uint32_t nm = 0;
    uint32_t ns = ref_plan(circle, cuts, ncuts, merged, &nm, solids);
    bool cut_zero = false, cut_circle = false;
    /* seam flags come straight from the merged cut list */
    for (uint32_t i = 0; i < nm; i++) {
        if (merged[i].start == 0) cut_zero = true;
        if (merged[i].end >= circle) cut_circle = true;
    }
    out.segments = ns;
    for (uint32_t s = 0; s < ns; s++) {
        uint32_t pn = ref_points(circle, base_slices, &solids[s], points);
        bool cap_start = (solids[s].start > 0) || cut_circle;
        bool cap_end = (solids[s].end < circle) || cut_zero;
        uint32_t caps = (cap_start ? 1u : 0u) + (cap_end ? 1u : 0u);
        out.caps += caps;
        out.vertices += 4 * pn + 4 * caps;
        /* each triangle is three 16-bit indices */
        out.indices += (8 * (pn - 1) + 2 * caps) * 3u;
        out.solid_units += solids[s].end - solids[s].start;
    }
    return out;
}

/*=== mesh inspection helpers ==============================================*/

typedef struct { float x, y, z; } vec3_t;

static size_t state_stride(const sshape_state_t* st) {
    sshape_optional_components_t comps = {
        .normals = !st->disable.normals,
        .texcoords = !st->disable.texcoords,
        .colors = !st->disable.colors,
    };
    return sshape_vertex_size(&comps);
}

static vec3_t mesh_pos(const sshape_state_t* st, uint32_t index) {
    size_t stride = state_stride(st);
    const uint8_t* p = (const uint8_t*)st->vertices.buffer.ptr + (size_t)index * stride;
    vec3_t v;
    memcpy(&v.x, p, sizeof(float));
    memcpy(&v.y, p + sizeof(float), sizeof(float));
    memcpy(&v.z, p + 2 * sizeof(float), sizeof(float));
    return v;
}

static uint32_t mesh_vertex_count(const sshape_state_t* st) {
    return (uint32_t)(st->vertices.data_size / state_stride(st));
}

static vec3_t vsub(vec3_t a, vec3_t b) { return (vec3_t){ a.x - b.x, a.y - b.y, a.z - b.z }; }
static vec3_t vcross(vec3_t a, vec3_t b) {
    return (vec3_t){
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}
static float vdot(vec3_t a, vec3_t b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

/*
    Weld vertices by position and verify that every geometric edge of the
    triangles in [base, base+num) is incident to exactly two triangles with
    opposite winding. Returns the signed triangle volume at the same time.
*/
static int inspect_mesh(const sshape_state_t* st, int base, int num,
    uint32_t total_vertices, double* out_volume)
{
    const uint16_t* idx = (const uint16_t*)st->indices.buffer.ptr;
    uint32_t* weld = (uint32_t*)malloc(sizeof(uint32_t) * total_vertices);
    vec3_t* unique = (vec3_t*)malloc(sizeof(vec3_t) * total_vertices);
    if (!weld || !unique) { free(weld); free(unique); return -1; }
    uint32_t nu = 0;
    const float eps = 1e-5f;
    for (uint32_t i = 0; i < total_vertices; i++) {
        vec3_t p = mesh_pos(st, i);
        uint32_t w = UINT32_MAX;
        for (uint32_t j = 0; j < nu; j++) {
            if (fabsf(unique[j].x - p.x) < eps &&
                fabsf(unique[j].y - p.y) < eps &&
                fabsf(unique[j].z - p.z) < eps) {
                w = j;
                break;
            }
        }
        if (w == UINT32_MAX) {
            w = nu++;
            unique[w] = p;
        }
        weld[i] = w;
    }

    typedef struct { uint32_t lo, hi; uint32_t ab, ba; } edge_t;
    edge_t* edges = (edge_t*)malloc(sizeof(edge_t) * (size_t)num * 3);
    uint32_t ne = 0;
    double volume = 0.0;
    if (!edges) { free(weld); free(unique); return -1; }
    for (int t = 0; t < num; t += 3) {
        uint32_t tri[3] = { weld[idx[base + t]], weld[idx[base + t + 1]], weld[idx[base + t + 2]] };
        vec3_t pa = unique[tri[0]], pb = unique[tri[1]], pc = unique[tri[2]];
        volume += (double)vdot(pa, vcross(vsub(pb, pa), vsub(pc, pa))) / 6.0;
        for (int e = 0; e < 3; e++) {
            uint32_t u = tri[e], v = tri[(e + 1) % 3];
            uint32_t lo = u < v ? u : v, hi = u < v ? v : u;
            uint32_t slot = UINT32_MAX;
            for (uint32_t k = 0; k < ne; k++) {
                if (edges[k].lo == lo && edges[k].hi == hi) { slot = k; break; }
            }
            if (slot == UINT32_MAX) {
                slot = ne++;
                edges[slot].lo = lo;
                edges[slot].hi = hi;
                edges[slot].ab = 0;
                edges[slot].ba = 0;
            }
            if (u == lo) edges[slot].ab++;
            else edges[slot].ba++;
        }
    }
    int ok = 1;
    for (uint32_t k = 0; k < ne; k++) {
        if (edges[k].ab != 1 || edges[k].ba != 1) { ok = 0; break; }
    }
    *out_volume = volume;
    free(edges);
    free(weld);
    free(unique);
    return ok;
}

static float analytic_volume(const sshape_annular_shield_t* p, uint32_t solid_units) {
    float ring_area = (float)M_PI * (p->outer_radius * p->outer_radius - p->inner_radius * p->inner_radius);
    return ring_area * p->thickness * ((float)solid_units / (float)p->circle_units);
}

/*
    Independent discrete volume: the actual mesh is a polygonal prism whose
    cylindrical walls are chords between the sample rays. One angular interval
    between rays a and b sweeps the quadrilateral R_a,R_b,r_b,r_a, whose area
    is 1/2 (R^2 - r^2) sin(theta_b - theta_a). Summing over every segment's
    sample points gives the exact volume of the faceted solid.
*/
static double discrete_volume(const sshape_annular_shield_t* p,
    const ref_interval_t* solids, uint32_t nsolids, uint32_t base_slices)
{
    uint32_t points[40];
    double area = 0.0;
    const double dtheta = 2.0 * M_PI / (double)p->circle_units;
    for (uint32_t s = 0; s < nsolids; s++) {
        uint32_t pn = ref_points(p->circle_units, base_slices, &solids[s], points);
        for (uint32_t j = 0; j + 1 < pn; j++) {
            area += 0.5 * ((double)p->outer_radius * p->outer_radius
                         - (double)p->inner_radius * p->inner_radius)
                    * sin(dtheta * (double)(points[j + 1] - points[j]));
        }
    }
    return area * (double)p->thickness;
}

/* Build one shield and run the full geometry battery against the reference. */
static int check_shield_geometry(const sshape_annular_shield_t* params,
    const sshape_optional_components_t* comps, uint32_t expect_solids, uint32_t expect_caps)
{
    static uint8_t vbuf[4096 * SSHAPE_MAX_VERTEX_SIZE];
    static uint16_t ibuf[24576];
    memset(vbuf, 0, sizeof vbuf);
    memset(ibuf, 0, sizeof ibuf);
    sshape_state_t st = {
        .disable = {
            .normals = !(comps ? comps->normals : true),
            .texcoords = !(comps ? comps->texcoords : true),
            .colors = !(comps ? comps->colors : true),
        },
        .vertices = { .buffer = { vbuf, sizeof vbuf } },
        .indices = { .buffer = { ibuf, sizeof ibuf } },
    };
    ref_mesh_t expect = ref_expected(params->circle_units, params->base_slices,
        params->cutouts, params->num_cutouts);
    TASK_CHECK(expect.segments == expect_solids);
    TASK_CHECK(expect.caps == expect_caps);

    sshape_sizes_t sizes = sshape_annular_shield_sizes(params, state_stride(&st));
    TASK_CHECK(sizes.vertices.num == expect.vertices);
    TASK_CHECK(sizes.indices.num == expect.indices);

    sshape_build_annular_shield(&st, params);
    TASK_CHECK(st.valid);

    if (expect.vertices == 0) {
        /* an all-cut build writes nothing at all (the element-range protocol
           has no empty range, so sshape_element_range must not be called) */
        TASK_CHECK(expect.indices == 0);
        TASK_CHECK(st.vertices.data_size == 0);
        TASK_CHECK(st.indices.data_size == 0);
        TASK_CHECK(st.vertices.shape_offset == 0);
        TASK_CHECK(st.indices.shape_offset == 0);
        return 0;
    }

    sshape_element_range_t range = sshape_element_range(&st);
    TASK_CHECK(range.base_element == 0);
    TASK_CHECK((uint32_t)range.num_elements == expect.indices);
    TASK_CHECK(mesh_vertex_count(&st) == expect.vertices);
    double volume = 0.0;
    int manifold = inspect_mesh(&st, range.base_element, range.num_elements,
        mesh_vertex_count(&st), &volume);
    TASK_CHECK(manifold == 1);

    /* independently re-plan and integrate the faceted (discrete) volume */
    ref_interval_t merged[64];
    ref_interval_t solids[33];
    uint32_t nm = 0;
    uint32_t nsolids = ref_plan(params->circle_units, params->cutouts, params->num_cutouts,
        merged, &nm, solids);
    TASK_CHECK(nsolids == expect.segments);
    const double want_discrete = discrete_volume(params, solids, nsolids, params->base_slices);
    TASK_CHECK(want_discrete > 0.0);
    /* outward winding gives a positive signed volume matching the prism volume */
    TASK_CHECK(volume > 0.0);
    TASK_CHECK(fabs(volume - want_discrete) < 1e-4 * want_discrete + 1e-7);

    /* the faceted volume must stay just under the exact circular-ring volume */
    const float want_analytic = analytic_volume(params, expect.solid_units);
    TASK_CHECK(volume <= (double)want_analytic * 1.0001);
    return 0;
}

/*=== normal group =========================================================*/

static int case_crossing_overlap(void) {
    /* three openings that overlap across the zero seam */
    sshape_annular_cutout_t cuts[] = {
        { 20, 8 },  /* 20..24 and 0..4 */
        { 2, 4 },   /* 2..6, overlaps the wrapped tail */
        { 22, 4 },  /* 22..24 and 0..2, duplicate-ish overlap */
    };
    sshape_annular_shield_t p = {
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .circle_units = 24, .base_slices = 8,
        .cutouts = cuts, .num_cutouts = 3,
    };
    /* merged cut: [0,6) + [20,24); one solid [6,20), two caps */
    return check_shield_geometry(&p, NULL, 1, 2);
}

static int case_touching_openings(void) {
    /* two openings whose endpoints meet exactly: [4,10) and [10,16) */
    sshape_annular_cutout_t cuts[] = { { 4, 6 }, { 10, 6 } };
    sshape_annular_shield_t p = {
        .inner_radius = 1.5f, .outer_radius = 2.5f, .thickness = 0.25f,
        .circle_units = 24, .base_slices = 6,
        .cutouts = cuts, .num_cutouts = 2,
    };
    /* merged cut [4,16); solids [0,4) and [16,24); no cap at the join or seam */
    return check_shield_geometry(&p, NULL, 2, 2);
}

static int case_solid_crosses_seam(void) {
    /* a single opening away from the seam leaves the solid joined across zero */
    sshape_annular_cutout_t cuts[] = { { 8, 4 } };
    sshape_annular_shield_t p = {
        .inner_radius = 0.5f, .outer_radius = 1.0f, .thickness = 1.0f,
        .circle_units = 16, .base_slices = 4,
        .cutouts = cuts, .num_cutouts = 1,
    };
    /* solid list entries [0,8) and [12,16), joined across the seam; the only
       radial caps are the two faces at units 8 and 12, none at the seam */
    return check_shield_geometry(&p, NULL, 2, 2);
}

static int case_no_cutout(void) {
    sshape_annular_shield_t p = {
        .inner_radius = 1.0f, .outer_radius = 3.0f, .thickness = 0.75f,
        .circle_units = 32, .base_slices = 8,
        .cutouts = NULL, .num_cutouts = 0,
    };
    /* one full ring, no radial caps at all */
    return check_shield_geometry(&p, NULL, 1, 0);
}

/*=== boundary group =======================================================*/

static int case_full_circle_cut(void) {
    sshape_annular_cutout_t cuts[] = { { 7, 24 } };
    sshape_annular_shield_t p = {
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .circle_units = 24, .base_slices = 8,
        .cutouts = cuts, .num_cutouts = 1,
    };
    return check_shield_geometry(&p, NULL, 0, 0);
}

static int case_full_circle_by_touching_pair(void) {
    /* two touching openings together cover the whole circle */
    sshape_annular_cutout_t cuts[] = { { 0, 12 }, { 12, 12 } };
    sshape_annular_shield_t p = {
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .circle_units = 24, .base_slices = 4,
        .cutouts = cuts, .num_cutouts = 2,
    };
    return check_shield_geometry(&p, NULL, 0, 0);
}

static int case_min_subdiv_unit_span(void) {
    /* minimum base subdivision and a one-unit opening off the base grid */
    sshape_annular_cutout_t cuts[] = { { 5, 1 } };
    sshape_annular_shield_t p = {
        .inner_radius = 2.0f, .outer_radius = 3.0f, .thickness = 0.4f,
        .circle_units = 16, .base_slices = 4,
        .cutouts = cuts, .num_cutouts = 1,
    };
    /* complement of the interior notch is two list entries [0,5) and [6,16)
       joined across the seam; caps only at the opening ends at units 5 and 6 */
    return check_shield_geometry(&p, NULL, 2, 2);
}

static int case_invalid_params(void) {
    sshape_annular_cutout_t cuts[] = { { 0, 1 } };
    sshape_annular_shield_t base = {
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .circle_units = 24, .base_slices = 8,
        .cutouts = cuts, .num_cutouts = 1,
    };
    static uint8_t vbuf[256 * SSHAPE_MAX_VERTEX_SIZE];
    static uint16_t ibuf[1024];
    sshape_annular_shield_t variants[9];
    memset(variants, 0, sizeof variants);
    /* the params struct stores a const cutout pointer, so each tampered
       variant gets its own mutable copy */
    sshape_annular_cutout_t mc[9][1];
    mc[0][0] = cuts[0]; mc[1][0] = cuts[0]; mc[2][0] = cuts[0];
    mc[3][0] = cuts[0]; mc[4][0] = cuts[0]; mc[5][0] = cuts[0];
    mc[6][0] = cuts[0]; mc[7][0] = cuts[0]; mc[8][0] = cuts[0];
    variants[0] = base; variants[0].inner_radius = 0.0f;
    variants[1] = base; variants[1].outer_radius = 1.0f;
    variants[2] = base; variants[2].thickness = -1.0f;
    variants[3] = base; variants[3].circle_units = 0;
    variants[4] = base; variants[4].base_slices = 3;
    variants[5] = base; variants[5].base_slices = 5;   /* 5 does not divide 24 */
    variants[6] = base; variants[6].cutouts = mc[6]; mc[6][0].start = 24;
    variants[7] = base; variants[7].cutouts = mc[7]; mc[7][0].span = 25;
    variants[8] = base; variants[8].cutouts = NULL; variants[8].num_cutouts = 2;
    for (int i = 0; i < 6; i++) variants[i].cutouts = mc[i];
    for (int i = 0; i < 9; i++) {
        memset(vbuf, 0xAB, sizeof vbuf);
        memset(ibuf, 0xCD, sizeof ibuf);
        sshape_state_t st = {
            .vertices = { .buffer = { vbuf, sizeof vbuf } },
            .indices = { .buffer = { ibuf, sizeof ibuf } },
        };
        sshape_build_annular_shield(&st, &variants[i]);
        TASK_CHECK(!st.valid);
        TASK_CHECK(st.vertices.data_size == 0);
        TASK_CHECK(st.indices.data_size == 0);
        TASK_CHECK(st.vertices.shape_offset == 0);
        TASK_CHECK(st.indices.shape_offset == 0);
    }
    /* span of zero is rejected as well */
    sshape_annular_cutout_t zero_cuts[1] = { cuts[0] };
    zero_cuts[0].span = 0;
    sshape_annular_shield_t zero_span = base;
    zero_span.cutouts = zero_cuts;
    sshape_state_t st = {
        .vertices = { .buffer = { vbuf, sizeof vbuf } },
        .indices = { .buffer = { ibuf, sizeof ibuf } },
    };
    sshape_build_annular_shield(&st, &zero_span);
    TASK_CHECK(!st.valid);
    return 0;
}

static int case_capacity_short_by_one_index(void) {
    sshape_annular_cutout_t cuts[] = { { 4, 6 } };
    sshape_annular_shield_t p = {
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .circle_units = 24, .base_slices = 8,
        .cutouts = cuts, .num_cutouts = 1,
    };
    sshape_sizes_t sizes = sshape_annular_shield_sizes(&p, SSHAPE_MAX_VERTEX_SIZE);
    TASK_CHECK(sizes.indices.num >= 3);

    /* first a successful build into generous buffers */
    static uint8_t vgood[1024 * SSHAPE_MAX_VERTEX_SIZE];
    static uint16_t igood[4096];
    memset(vgood, 0, sizeof vgood);
    memset(igood, 0, sizeof igood);
    sshape_state_t good = {
        .vertices = { .buffer = { vgood, sizeof vgood } },
        .indices = { .buffer = { igood, sizeof igood } },
    };
    sshape_build_annular_shield(&good, &p);
    TASK_CHECK(good.valid);
    sshape_element_range_t before = sshape_element_range(&good);

    /* a second state sharing the vertex buffer but one index short */
    static uint16_t ishort_mem[4096];
    memset(ishort_mem, 0x77, sizeof ishort_mem);
    sshape_state_t short_state = {
        .vertices = { .buffer = { vgood, sizeof vgood },
                      .data_size = good.vertices.data_size,
                      .shape_offset = good.vertices.shape_offset },
        .indices = { .buffer = { ishort_mem, sizes.indices.size - sizeof(uint16_t) },
                     .data_size = 0, .shape_offset = 0 },
    };
    static uint8_t vsnapshot[sizeof vgood];
    static uint16_t isnapshot[4096];
    memcpy(vsnapshot, vgood, sizeof vgood);
    memcpy(isnapshot, ishort_mem, sizeof ishort_mem);
    sshape_build_annular_shield(&short_state, &p);
    TASK_CHECK(!short_state.valid);
    TASK_CHECK(short_state.vertices.data_size == good.vertices.data_size);
    TASK_CHECK(short_state.indices.data_size == 0);
    TASK_CHECK(memcmp(vgood, vsnapshot, sizeof vgood) == 0);
    TASK_CHECK(memcmp(ishort_mem, isnapshot, sizeof ishort_mem) == 0);

    /* a short vertex buffer must likewise leave everything untouched */
    static uint8_t vshort_mem[1024 * SSHAPE_MAX_VERTEX_SIZE];
    memset(vshort_mem, 0x55, sizeof vshort_mem);
    sshape_state_t vshort = {
        .vertices = { .buffer = { vshort_mem, sizes.vertices.size - 1 } },
        .indices = { .buffer = { igood, sizeof igood },
                     .data_size = good.indices.data_size,
                     .shape_offset = good.indices.shape_offset },
    };
    static uint16_t isnap2[4096];
    memcpy(isnap2, igood, sizeof igood);
    sshape_build_annular_shield(&vshort, &p);
    TASK_CHECK(!vshort.valid);
    TASK_CHECK(vshort.vertices.data_size == 0);
    TASK_CHECK(vshort.indices.data_size == good.indices.data_size);
    TASK_CHECK(memcmp(igood, isnap2, sizeof igood) == 0);

    /* the earlier element range survived all failed writes */
    sshape_element_range_t after = sshape_element_range(&good);
    TASK_CHECK(after.base_element == before.base_element);
    TASK_CHECK(after.num_elements == before.num_elements);
    return 0;
}

static int case_index_overflow_guard(void) {
    sshape_annular_cutout_t cuts[] = { { 0, 1 } };
    sshape_annular_shield_t p = {
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .circle_units = 24, .base_slices = 8,
        .cutouts = cuts, .num_cutouts = 1,
    };
    static uint8_t vbuf[(65536 + 64) * SSHAPE_MAX_VERTEX_SIZE];
    static uint16_t ibuf[4096];
    memset(vbuf, 0, sizeof vbuf);
    memset(ibuf, 0, sizeof ibuf);
    sshape_state_t st = {
        .vertices = { .buffer = { vbuf, sizeof vbuf } },
        .indices = { .buffer = { ibuf, sizeof ibuf } },
    };
    /* pretend 65536 vertices are already in use: new indices could not fit in 16 bits */
    st.vertices.data_size = 65536 * SSHAPE_MAX_VERTEX_SIZE;
    st.vertices.shape_offset = st.vertices.data_size;
    sshape_build_annular_shield(&st, &p);
    TASK_CHECK(!st.valid);
    TASK_CHECK(st.vertices.data_size == 65536 * SSHAPE_MAX_VERTEX_SIZE);
    TASK_CHECK(st.indices.data_size == 0);
    return 0;
}

/*=== compatibility group ==================================================*/

static int case_append_and_merge(void) {
    static uint8_t vbuf[2048 * SSHAPE_MAX_VERTEX_SIZE];
    static uint16_t ibuf[12288];
    memset(vbuf, 0, sizeof vbuf);
    memset(ibuf, 0, sizeof ibuf);
    sshape_state_t st = {
        .vertices = { .buffer = { vbuf, sizeof vbuf } },
        .indices = { .buffer = { ibuf, sizeof ibuf } },
    };
    sshape_torus_t torus_params = { .sides = 8, .rings = 7 };
    sshape_build_torus(&st, &torus_params);
    TASK_CHECK(st.valid);
    sshape_element_range_t torus = sshape_element_range(&st);
    TASK_CHECK(torus.base_element == 0);
    TASK_CHECK(torus.num_elements == 8 * 7 * 6);
    uint32_t torus_verts = mesh_vertex_count(&st);
    TASK_CHECK(torus_verts == (8 + 1) * (7 + 1));

    sshape_annular_cutout_t cuts[] = { { 4, 6 } };
    sshape_annular_shield_t p = {
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .circle_units = 24, .base_slices = 8,
        .cutouts = cuts, .num_cutouts = 1,
    };
    ref_mesh_t expect = ref_expected(24, 8, cuts, 1);
    sshape_build_annular_shield(&st, &p);
    TASK_CHECK(st.valid);
    sshape_element_range_t appended = sshape_element_range(&st);
    TASK_CHECK(appended.base_element == torus.num_elements);
    TASK_CHECK((uint32_t)appended.num_elements == expect.indices);
    TASK_CHECK(mesh_vertex_count(&st) == torus_verts + expect.vertices);

    /* every new index stays inside the shield's own vertex window */
    const uint16_t* idx = (const uint16_t*)ibuf;
    for (int i = appended.base_element; i < appended.base_element + appended.num_elements; i++) {
        TASK_CHECK((uint32_t)idx[i] >= torus_verts);
        TASK_CHECK((uint32_t)idx[i] < mesh_vertex_count(&st));
    }

    /* a merged shield extends the current element range instead of opening one */
    sshape_element_range_t pre_merge = sshape_element_range(&st);
    sshape_annular_shield_t p2 = p;
    p2.merge = true;
    sshape_build_annular_shield(&st, &p2);
    TASK_CHECK(st.valid);
    sshape_element_range_t merged = sshape_element_range(&st);
    TASK_CHECK(merged.base_element == pre_merge.base_element);
    TASK_CHECK(merged.num_elements == pre_merge.num_elements + (int)expect.indices);
    TASK_CHECK(mesh_vertex_count(&st) == torus_verts + 2 * expect.vertices);
    return 0;
}

static int case_optional_components(void) {
    sshape_annular_cutout_t cuts[] = { { 20, 8 }, { 2, 4 } };
    sshape_annular_shield_t p = {
        .inner_radius = 1.0f, .outer_radius = 2.25f, .thickness = 0.6f,
        .circle_units = 24, .base_slices = 6,
        .cutouts = cuts, .num_cutouts = 2,
    };
    sshape_optional_components_t full = { .normals = true, .texcoords = true, .colors = true };
    sshape_optional_components_t positions_only = { 0 };
    int rc = check_shield_geometry(&p, &full, 1, 2);
    if (rc) return rc;
    rc = check_shield_geometry(&p, &positions_only, 1, 2);
    if (rc) return rc;

    /* confirm the strides really differ while positions stay equally valid */
    TASK_CHECK(sshape_vertex_size(&full) == SSHAPE_MAX_VERTEX_SIZE);
    TASK_CHECK(sshape_vertex_size(&positions_only) == SSHAPE_MIN_VERTEX_SIZE);
    return 0;
}

static int case_sizes_query_and_empty_preservation(void) {
    static uint8_t vbuf[1024 * SSHAPE_MAX_VERTEX_SIZE];
    static uint16_t ibuf[4096];
    memset(vbuf, 0, sizeof vbuf);
    memset(ibuf, 0, sizeof ibuf);
    sshape_state_t st = {
        .vertices = { .buffer = { vbuf, sizeof vbuf } },
        .indices = { .buffer = { ibuf, sizeof ibuf } },
    };
    sshape_torus_t small_torus = { .sides = 4, .rings = 4 };
    sshape_build_torus(&st, &small_torus);
    TASK_CHECK(st.valid);
    sshape_element_range_t before = sshape_element_range(&st);
    size_t before_v = st.vertices.data_size;
    size_t before_i = st.indices.data_size;

    /* an all-cut shield succeeds but adds nothing and keeps the old range */
    sshape_annular_cutout_t all[] = { { 0, 24 } };
    sshape_annular_shield_t empty = {
        .inner_radius = 1.0f, .outer_radius = 2.0f, .thickness = 0.5f,
        .circle_units = 24, .base_slices = 8,
        .cutouts = all, .num_cutouts = 1,
    };
    sshape_sizes_t zero_sizes = sshape_annular_shield_sizes(&empty, SSHAPE_MAX_VERTEX_SIZE);
    TASK_CHECK(zero_sizes.vertices.num == 0 && zero_sizes.indices.num == 0);
    sshape_build_annular_shield(&st, &empty);
    TASK_CHECK(st.valid);
    TASK_CHECK(st.vertices.data_size == before_v);
    TASK_CHECK(st.indices.data_size == before_i);
    sshape_element_range_t after = sshape_element_range(&st);
    TASK_CHECK(after.base_element == before.base_element);
    TASK_CHECK(after.num_elements == before.num_elements);

    /* merging an empty shield into the range cannot move the offsets either */
    empty.merge = true;
    sshape_build_annular_shield(&st, &empty);
    TASK_CHECK(st.valid);
    TASK_CHECK(st.vertices.data_size == before_v);
    TASK_CHECK(st.indices.data_size == before_i);
    sshape_element_range_t after2 = sshape_element_range(&st);
    TASK_CHECK(after2.base_element == before.base_element);
    TASK_CHECK(after2.num_elements == before.num_elements);
    return 0;
}

/*=== registration =========================================================*/

const struct task_case task_cases[] = {
    { "normal", "crossing_overlap", case_crossing_overlap },
    { "normal", "touching_openings", case_touching_openings },
    { "normal", "solid_crosses_seam", case_solid_crosses_seam },
    { "normal", "no_cutout", case_no_cutout },

    { "boundary", "full_circle_cut", case_full_circle_cut },
    { "boundary", "full_circle_by_touching_pair", case_full_circle_by_touching_pair },
    { "boundary", "min_subdiv_unit_span", case_min_subdiv_unit_span },
    { "boundary", "invalid_params", case_invalid_params },
    { "boundary", "capacity_short_by_one_index", case_capacity_short_by_one_index },
    { "boundary", "index_overflow_guard", case_index_overflow_guard },

    { "compatibility", "append_and_merge", case_append_and_merge },
    { "compatibility", "optional_components", case_optional_components },
    { "compatibility", "sizes_query_and_empty_preservation", case_sizes_query_and_empty_preservation },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
