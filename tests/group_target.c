#include "task_support/check.h"
#include "plutovg.h"

#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

#define TOL (2.0 / 255.0 + 1e-6)

typedef struct {
    double r, g, b, a;
} fpx_t; /* premultiplied normalized channels */

typedef struct {
    fpx_t C; /* group color, starts at backdrop */
    double A; /* contribution alpha */
    double K; /* accumulated shape */
} fgroup_t;

static void fbegin(fgroup_t* g, const fpx_t* B)
{
    g->C = B ? *B : (fpx_t){0.0, 0.0, 0.0, 0.0};
    g->A = 0.0;
    g->K = 0.0;
}

static void fobject(fgroup_t* g, const fpx_t* B, int knockout, fpx_t s, double a, double k)
{
    if(knockout) {
        fpx_t b = B ? *B : (fpx_t){0.0, 0.0, 0.0, 0.0};
        g->C.r = s.r + (1.0 - k) * g->C.r + (k - a) * b.r;
        g->C.g = s.g + (1.0 - k) * g->C.g + (k - a) * b.g;
        g->C.b = s.b + (1.0 - k) * g->C.b + (k - a) * b.b;
        g->C.a = s.a + (1.0 - k) * g->C.a + (k - a) * b.a;
        g->A = a + (1.0 - k) * g->A;
    } else {
        g->C.r = s.r + (1.0 - a) * g->C.r;
        g->C.g = s.g + (1.0 - a) * g->C.g;
        g->C.b = s.b + (1.0 - a) * g->C.b;
        g->C.a = s.a + (1.0 - a) * g->C.a;
        g->A = a + (1.0 - a) * g->A;
    }

    g->K = k + (1.0 - k) * g->K;
}

static void fend(const fgroup_t* g, const fpx_t* B, double opacity, fpx_t* s, double* a, double* k)
{
    fpx_t b = B ? *B : (fpx_t){0.0, 0.0, 0.0, 0.0};
    s->r = (g->C.r - (1.0 - g->A) * b.r) * opacity;
    s->g = (g->C.g - (1.0 - g->A) * b.g) * opacity;
    s->b = (g->C.b - (1.0 - g->A) * b.b) * opacity;
    s->a = (g->C.a - (1.0 - g->A) * b.a) * opacity;
    *a = g->A * opacity;
    *k = g->K;
}

static void froot(fpx_t* dst, fpx_t s, double a)
{
    dst->r = s.r + (1.0 - a) * dst->r;
    dst->g = s.g + (1.0 - a) * dst->g;
    dst->b = s.b + (1.0 - a) * dst->b;
    dst->a = s.a + (1.0 - a) * dst->a;
}

static uint32_t get_px(const plutovg_surface_t* s, int x, int y)
{
    const unsigned char* data = plutovg_surface_get_data(s);
    return *(const uint32_t*)(data + y * plutovg_surface_get_stride(s) + x * 4);
}

static int ch_eq(uint32_t p, int shift, double v)
{
    return fabs(((p >> shift) & 0xff) / 255.0 - v) <= TOL;
}

static int px_eq(const plutovg_surface_t* s, int x, int y, double r, double g, double b, double a)
{
    uint32_t p = get_px(s, x, y);
    return ch_eq(p, 16, r) && ch_eq(p, 8, g) && ch_eq(p, 0, b) && ch_eq(p, 24, a);
}

static int surf_near(const plutovg_surface_t* s1, const plutovg_surface_t* s2, int w, int h)
{
    for(int y = 0; y < h; ++y) {
        for(int x = 0; x < w; ++x) {
            uint32_t p = get_px(s1, x, y);
            uint32_t q = get_px(s2, x, y);
            for(int shift = 0; shift < 32; shift += 8) {
                int c1 = (p >> shift) & 0xff;
                int c2 = (q >> shift) & 0xff;
                if(abs(c1 - c2) > 2)
                    return 0;
            }
        }
    }

    return 1;
}

/* shape: a normal group composites like plain source-over */
static int case_shape_normal_src_over(void)
{
    plutovg_surface_t* s = plutovg_surface_create(3, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(plutovg_canvas_begin_group(c, false, false, 1.0f));
    plutovg_canvas_set_rgba(c, 1, 0, 0, 0.5f);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    plutovg_canvas_set_rgba(c, 0, 0, 1, 0.5f);
    plutovg_canvas_fill_rect(c, 1, 0, 2, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));

    fpx_t red = {0.5, 0.0, 0.0, 0.5};
    fpx_t blue = {0.0, 0.0, 0.5, 0.5};
    fgroup_t g0, g1, g2;
    fbegin(&g0, NULL);
    fobject(&g0, NULL, 0, red, 0.5, 1.0);
    fbegin(&g1, NULL);
    fobject(&g1, NULL, 0, red, 0.5, 1.0);
    fobject(&g1, NULL, 0, blue, 0.5, 1.0);
    fbegin(&g2, NULL);
    fobject(&g2, NULL, 0, blue, 0.5, 1.0);
    TASK_CHECK(px_eq(s, 0, 0, g0.C.r, g0.C.g, g0.C.b, g0.C.a));
    TASK_CHECK(px_eq(s, 1, 0, g1.C.r, g1.C.g, g1.C.b, g1.C.a));
    TASK_CHECK(px_eq(s, 2, 0, g2.C.r, g2.C.g, g2.C.b, g2.C.a));

    plutovg_surface_t* s2 = plutovg_surface_create(3, 1);
    plutovg_canvas_t* c2 = plutovg_canvas_create(s2);
    plutovg_canvas_set_rgba(c2, 1, 0, 0, 0.5f);
    plutovg_canvas_fill_rect(c2, 0, 0, 2, 1);
    plutovg_canvas_set_rgba(c2, 0, 0, 1, 0.5f);
    plutovg_canvas_fill_rect(c2, 1, 0, 2, 1);
    TASK_CHECK(surf_near(s, s2, 3, 1));

    plutovg_canvas_destroy(c2);
    plutovg_surface_destroy(s2);
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* shape: a fully transparent object still knocks out siblings via its shape */
static int case_shape_knockout_transparent_source(void)
{
    plutovg_surface_t* s = plutovg_surface_create(3, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, true, 1.0f));
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_fill_rect(c, 0, 0, 3, 1);
    plutovg_canvas_set_rgba(c, 1, 0, 0, 0.0f);
    plutovg_canvas_fill_rect(c, 1, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));

    TASK_CHECK(px_eq(s, 0, 0, 1, 0, 0, 1));
    TASK_CHECK(get_px(s, 1, 0) == 0); /* knocked out completely */
    TASK_CHECK(px_eq(s, 2, 0, 1, 0, 0, 1));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* shape: anti-aliased edges knock out by coverage, not by alpha */
static int case_shape_knockout_fractional_edge(void)
{
    plutovg_surface_t* s = plutovg_surface_create(3, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, true, 1.0f));
    plutovg_canvas_set_rgb(c, 0, 1, 0);
    plutovg_canvas_fill_rect(c, 0, 0, 3, 1);
    plutovg_canvas_set_rgba(c, 1, 0, 0, 0.0f);
    plutovg_canvas_fill_rect(c, 1.5f, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));

    fgroup_t g;
    fbegin(&g, NULL);
    fobject(&g, NULL, 1, (fpx_t){0.0, 1.0, 0.0, 1.0}, 1.0, 1.0);
    fobject(&g, NULL, 1, (fpx_t){0.0, 0.0, 0.0, 0.0}, 0.0, 0.5);
    fpx_t out;
    double a, k;
    fend(&g, NULL, 1.0, &out, &a, &k);
    TASK_CHECK(px_eq(s, 0, 0, 0, 1, 0, 1));
    TASK_CHECK(px_eq(s, 1, 0, out.r, out.g, out.b, a));
    TASK_CHECK(px_eq(s, 2, 0, out.r, out.g, out.b, a));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* shape: a stroke call is a single object with fractional coverage */
static int case_shape_stroke_object(void)
{
    plutovg_surface_t* s = plutovg_surface_create(3, 2);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 1.0f));
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_set_line_width(c, 1.0f);
    plutovg_canvas_move_to(c, 0, 1);
    plutovg_canvas_line_to(c, 3, 1);
    plutovg_canvas_stroke(c);
    TASK_CHECK(plutovg_canvas_end_group(c));

    TASK_CHECK(px_eq(s, 1, 0, 0.5, 0, 0, 0.5));
    TASK_CHECK(px_eq(s, 1, 1, 0.5, 0, 0, 0.5));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* backdrop: non-isolated normal group over an opaque background */
static int case_backdrop_non_isolated_normal(void)
{
    plutovg_surface_t* s = plutovg_surface_create(2, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_canvas_set_rgb(c, 0.2f, 0.4f, 0.6f);
    plutovg_canvas_paint(c);
    TASK_CHECK(plutovg_canvas_begin_group(c, false, false, 1.0f));
    plutovg_canvas_set_rgba(c, 1, 0, 0, 0.5f);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));

    fpx_t B = {0.2, 0.4, 0.6, 1.0};
    fgroup_t g;
    fbegin(&g, &B);
    fobject(&g, &B, 0, (fpx_t){0.5, 0.0, 0.0, 0.5}, 0.5, 1.0);
    fpx_t out;
    double a, k;
    fend(&g, &B, 1.0, &out, &a, &k);
    fpx_t root = B;
    froot(&root, out, a);
    TASK_CHECK(px_eq(s, 0, 0, root.r, root.g, root.b, root.a));
    TASK_CHECK(px_eq(s, 1, 0, root.r, root.g, root.b, root.a));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* backdrop: knockout of a transparent object restores the backdrop exactly */
static int case_backdrop_knockout_restores_background(void)
{
    plutovg_surface_t* s = plutovg_surface_create(2, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_canvas_set_rgb(c, 0.2f, 0.4f, 0.6f);
    plutovg_canvas_paint(c);
    TASK_CHECK(plutovg_canvas_begin_group(c, false, true, 1.0f));
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    plutovg_canvas_set_rgba(c, 0, 1, 0, 0.0f);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));

    TASK_CHECK(get_px(s, 0, 0) == 0xff336699u);
    TASK_CHECK(get_px(s, 1, 0) == 0xff336699u);
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* backdrop: group opacity scales the contribution, not the backdrop */
static int case_backdrop_group_opacity(void)
{
    plutovg_surface_t* s = plutovg_surface_create(1, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_canvas_set_rgb(c, 0, 0, 0);
    plutovg_canvas_paint(c);
    TASK_CHECK(plutovg_canvas_begin_group(c, false, false, 0.5f));
    plutovg_canvas_set_rgb(c, 1, 1, 1);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));

    fpx_t B = {0.0, 0.0, 0.0, 1.0};
    fgroup_t g;
    fbegin(&g, &B);
    fobject(&g, &B, 0, (fpx_t){1.0, 1.0, 1.0, 1.0}, 1.0, 1.0);
    fpx_t out;
    double a, k;
    fend(&g, &B, 0.5, &out, &a, &k);
    fpx_t root = B;
    froot(&root, out, a);
    TASK_CHECK(px_eq(s, 0, 0, root.r, root.g, root.b, root.a));
    TASK_CHECK(root.a == 1.0);
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* backdrop: fractional clip limits object coverage, paint() included */
static int case_backdrop_fractional_clip_paint(void)
{
    plutovg_surface_t* s = plutovg_surface_create(3, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 1.0f));
    plutovg_canvas_clip_rect(c, 0.5f, 0, 2, 1);
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_paint(c);
    TASK_CHECK(plutovg_canvas_end_group(c));

    TASK_CHECK(px_eq(s, 0, 0, 0.5, 0, 0, 0.5));
    TASK_CHECK(px_eq(s, 1, 0, 1, 0, 0, 1));
    TASK_CHECK(px_eq(s, 2, 0, 0.5, 0, 0, 0.5));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* nesting: a subgroup enters a knockout parent as one single object */
static int case_nesting_subgroup_single_object(void)
{
    plutovg_surface_t* s = plutovg_surface_create(2, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, true, 1.0f));
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 1.0f));
    plutovg_canvas_set_rgba(c, 0, 1, 0, 0.5f);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    plutovg_canvas_set_rgba(c, 0, 0, 1, 0.5f);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));
    TASK_CHECK(plutovg_canvas_end_group(c));

    fgroup_t sub;
    fbegin(&sub, NULL);
    fobject(&sub, NULL, 0, (fpx_t){0.0, 0.5, 0.0, 0.5}, 0.5, 1.0);
    fobject(&sub, NULL, 0, (fpx_t){0.0, 0.0, 0.5, 0.5}, 0.5, 1.0);
    fpx_t sobj;
    double sa, sk;
    fend(&sub, NULL, 1.0, &sobj, &sa, &sk);

    fgroup_t parent;
    fbegin(&parent, NULL);
    fobject(&parent, NULL, 1, (fpx_t){1.0, 0.0, 0.0, 1.0}, 1.0, 1.0);
    fobject(&parent, NULL, 1, sobj, sa, sk);
    fpx_t out;
    double a, k;
    fend(&parent, NULL, 1.0, &out, &a, &k);
    TASK_CHECK(px_eq(s, 0, 0, out.r, out.g, out.b, a));
    TASK_CHECK(px_eq(s, 1, 0, out.r, out.g, out.b, a));
    TASK_CHECK(px_eq(s, 0, 0, 0, 0.25, 0.5, 0.75));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* nesting: a zero-opacity subgroup still knocks out via its unscaled shape */
static int case_nesting_zero_opacity_subgroup(void)
{
    plutovg_surface_t* s = plutovg_surface_create(2, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, true, 1.0f));
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 0.0f));
    plutovg_canvas_set_rgb(c, 0, 1, 0);
    plutovg_canvas_fill_rect(c, 1, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));
    TASK_CHECK(plutovg_canvas_end_group(c));

    TASK_CHECK(px_eq(s, 0, 0, 1, 0, 0, 1));
    TASK_CHECK(get_px(s, 1, 0) == 0); /* knocked out by invisible subgroup */
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* nesting: three levels of groups with fractional opacities stay in float */
static int case_nesting_deep_three_levels(void)
{
    plutovg_surface_t* s = plutovg_surface_create(1, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 0.8f));
    plutovg_canvas_set_rgba(c, 1, 0, 0, 0.5f);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 0.6f));
    plutovg_canvas_set_rgba(c, 0, 1, 0, 0.5f);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, true, 1.0f));
    plutovg_canvas_set_rgb(c, 0, 0, 1);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    plutovg_canvas_set_rgba(c, 1, 1, 1, 0.25f);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));
    TASK_CHECK(plutovg_canvas_end_group(c));
    TASK_CHECK(plutovg_canvas_end_group(c));

    fgroup_t g3;
    fbegin(&g3, NULL);
    fobject(&g3, NULL, 1, (fpx_t){0.0, 0.0, 1.0, 1.0}, 1.0, 1.0);
    fobject(&g3, NULL, 1, (fpx_t){0.25, 0.25, 0.25, 0.25}, 0.25, 1.0);
    fpx_t s3;
    double a3, k3;
    fend(&g3, NULL, 1.0, &s3, &a3, &k3);

    fgroup_t g2;
    fbegin(&g2, NULL);
    fobject(&g2, NULL, 0, (fpx_t){0.0, 0.5, 0.0, 0.5}, 0.5, 1.0);
    fobject(&g2, NULL, 0, s3, a3, k3);
    fpx_t s2;
    double a2, k2;
    fend(&g2, NULL, 0.6, &s2, &a2, &k2);

    fgroup_t g1;
    fbegin(&g1, NULL);
    fobject(&g1, NULL, 0, (fpx_t){0.5, 0.0, 0.0, 0.5}, 0.5, 1.0);
    fobject(&g1, NULL, 0, s2, a2, k2);
    fpx_t s1;
    double a1, k1;
    fend(&g1, NULL, 0.8, &s1, &a1, &k1);

    fpx_t root = {0.0, 0.0, 0.0, 0.0};
    froot(&root, s1, a1);
    TASK_CHECK(px_eq(s, 0, 0, root.r, root.g, root.b, root.a));
    TASK_CHECK(px_eq(s, 0, 0, 0.37, 0.3, 0.12, 0.55));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* nesting: texture paints work inside groups, texture opacity included */
static int case_nesting_texture_paint(void)
{
    plutovg_surface_t* tex = plutovg_surface_create(2, 2);
    uint32_t* data = (uint32_t*)plutovg_surface_get_data(tex);
    for(int i = 0; i < 4; ++i)
        data[i] = 0xff6432c8u;

    plutovg_surface_t* s = plutovg_surface_create(2, 2);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 1.0f));
    plutovg_canvas_set_texture(c, tex, PLUTOVG_TEXTURE_TYPE_TILED, 0.5f, NULL);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 2);
    TASK_CHECK(plutovg_canvas_end_group(c));
    plutovg_surface_destroy(tex);

    const double tr = 100.0 / 255.0, tg = 50.0 / 255.0, tb = 200.0 / 255.0;
    fgroup_t g;
    fbegin(&g, NULL);
    fobject(&g, NULL, 0, (fpx_t){tr * 0.5, tg * 0.5, tb * 0.5, 0.5}, 0.5, 1.0);
    fpx_t out;
    double a, k;
    fend(&g, NULL, 1.0, &out, &a, &k);
    TASK_CHECK(px_eq(s, 0, 0, out.r, out.g, out.b, a));
    TASK_CHECK(px_eq(s, 1, 1, out.r, out.g, out.b, a));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* nesting: non-transparent backdrops at both levels with a knockout parent */
static int case_nesting_non_isolated_backdrops(void)
{
    plutovg_surface_t* s = plutovg_surface_create(1, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_canvas_set_rgb(c, 0.2f, 0.4f, 0.6f);
    plutovg_canvas_paint(c);
    TASK_CHECK(plutovg_canvas_begin_group(c, false, true, 1.0f));
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_begin_group(c, false, false, 1.0f));
    plutovg_canvas_set_rgba(c, 0, 1, 0, 0.5f);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));
    TASK_CHECK(plutovg_canvas_end_group(c));

    fpx_t B = {0.2, 0.4, 0.6, 1.0};
    fgroup_t sub;
    fpx_t Bsub = {1.0, 0.0, 0.0, 1.0}; /* parent color after the red object */
    fbegin(&sub, &Bsub);
    fobject(&sub, &Bsub, 0, (fpx_t){0.0, 0.5, 0.0, 0.5}, 0.5, 1.0);
    fpx_t sobj;
    double sa, sk;
    fend(&sub, &Bsub, 1.0, &sobj, &sa, &sk);

    fgroup_t parent;
    fbegin(&parent, &B);
    fobject(&parent, &B, 1, (fpx_t){1.0, 0.0, 0.0, 1.0}, 1.0, 1.0);
    fobject(&parent, &B, 1, sobj, sa, sk);
    fpx_t out;
    double a, k;
    fend(&parent, &B, 1.0, &out, &a, &k);
    fpx_t root = B;
    froot(&root, out, a);
    TASK_CHECK(px_eq(s, 0, 0, root.r, root.g, root.b, root.a));
    TASK_CHECK(px_eq(s, 0, 0, 0.1, 0.7, 0.3, 1.0));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* state: save/restore inside a group, then keep drawing */
static int case_state_save_restore_draw(void)
{
    plutovg_surface_t* s = plutovg_surface_create(2, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 1.0f));
    plutovg_color_t col;
    plutovg_canvas_get_paint(c, &col);
    TASK_CHECK(fabs(col.r - 1.0f) < 1e-6f && fabs(col.g) < 1e-6f && fabs(col.a - 1.0f) < 1e-6f);
    plutovg_canvas_save(c);
    plutovg_canvas_set_rgb(c, 0, 1, 0);
    plutovg_canvas_set_opacity(c, 0.5f);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    plutovg_canvas_restore(c);
    plutovg_canvas_fill_rect(c, 1, 0, 1, 1);
    plutovg_canvas_translate(c, 10, 10);
    TASK_CHECK(plutovg_canvas_end_group(c));

    plutovg_matrix_t m;
    plutovg_canvas_get_matrix(c, &m);
    TASK_CHECK(m.a == 1.0f && m.b == 0.0f && m.c == 0.0f && m.d == 1.0f && m.e == 0.0f && m.f == 0.0f);
    plutovg_canvas_get_paint(c, &col);
    TASK_CHECK(fabs(col.r - 1.0f) < 1e-6f && fabs(col.g) < 1e-6f && fabs(col.b) < 1e-6f);
    TASK_CHECK(plutovg_canvas_get_opacity(c) == 1.0f);
    TASK_CHECK(px_eq(s, 0, 0, 0, 0.5, 0, 0.5));
    TASK_CHECK(px_eq(s, 1, 0, 1, 0, 0, 1));

    /* states saved before a group survive it */
    plutovg_canvas_save(c);
    plutovg_canvas_set_rgb(c, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 1.0f));
    TASK_CHECK(plutovg_canvas_end_group(c));
    plutovg_canvas_restore(c);
    plutovg_canvas_get_paint(c, &col);
    TASK_CHECK(fabs(col.r - 1.0f) < 1e-6f && fabs(col.g) < 1e-6f && fabs(col.b) < 1e-6f);
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* state: restore cannot cross the group boundary, end restores the parent */
static int case_state_restore_boundary(void)
{
    plutovg_surface_t* s = plutovg_surface_create(1, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_canvas_set_opacity(c, 0.7f);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 1.0f));
    TASK_CHECK(plutovg_canvas_get_opacity(c) == 0.7f);
    plutovg_canvas_restore(c); /* no save inside the group: must be a no-op */
    TASK_CHECK(plutovg_canvas_get_opacity(c) == 0.7f);
    plutovg_canvas_save(c);
    plutovg_canvas_save(c);
    plutovg_canvas_restore(c);
    plutovg_canvas_restore(c);
    plutovg_canvas_restore(c); /* one too many: must stop at the boundary */
    TASK_CHECK(plutovg_canvas_get_opacity(c) == 0.7f);
    plutovg_canvas_set_opacity(c, 0.3f);
    TASK_CHECK(plutovg_canvas_end_group(c));
    TASK_CHECK(plutovg_canvas_get_opacity(c) == 0.7f);
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* state: the parent path survives the group, the group path starts empty */
static int case_state_parent_path_preserved(void)
{
    plutovg_surface_t* s = plutovg_surface_create(2, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_canvas_rect(c, 0, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 1.0f));
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_fill(c); /* empty group path: draws nothing */
    plutovg_canvas_rect(c, 1, 0, 1, 1);
    plutovg_canvas_fill(c);
    TASK_CHECK(plutovg_canvas_end_group(c));
    plutovg_canvas_set_rgb(c, 0, 0, 1);
    plutovg_canvas_fill(c); /* fills the preserved parent path */

    TASK_CHECK(px_eq(s, 0, 0, 0, 0, 1, 1));
    TASK_CHECK(px_eq(s, 1, 0, 1, 0, 0, 1));
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* state: invalid opacity is rejected without side effects, unbalanced end fails */
static int case_state_invalid_args(void)
{
    plutovg_surface_t* s = plutovg_surface_create(1, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    TASK_CHECK(!plutovg_canvas_begin_group(c, false, false, -0.5f));
    TASK_CHECK(!plutovg_canvas_begin_group(c, false, false, 1.5f));
    TASK_CHECK(!plutovg_canvas_begin_group(c, false, false, NAN));
    TASK_CHECK(!plutovg_canvas_begin_group(c, false, false, INFINITY));
    TASK_CHECK(!plutovg_canvas_end_group(c));
    TASK_CHECK(plutovg_canvas_get_opacity(c) == 1.0f);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 0.0f));
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_end_group(c));
    TASK_CHECK(!plutovg_canvas_end_group(c));
    TASK_CHECK(get_px(s, 0, 0) == 0); /* zero-opacity group publishes nothing */
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(s);
    return 0;
}

/* state: destroying a canvas with open groups frees them without publishing */
static int case_state_destroy_open_groups(void)
{
    plutovg_surface_t* s = plutovg_surface_create(2, 1);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_canvas_set_rgb(c, 1, 0, 0);
    plutovg_canvas_fill_rect(c, 0, 0, 1, 1);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, false, 1.0f));
    plutovg_canvas_set_rgb(c, 0, 1, 0);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    TASK_CHECK(plutovg_canvas_begin_group(c, true, true, 0.5f));
    plutovg_canvas_set_rgb(c, 0, 0, 1);
    plutovg_canvas_fill_rect(c, 0, 0, 2, 1);
    plutovg_canvas_destroy(c);

    TASK_CHECK(px_eq(s, 0, 0, 1, 0, 0, 1));
    TASK_CHECK(get_px(s, 1, 0) == 0);
    plutovg_surface_destroy(s);
    return 0;
}

const struct task_case task_cases[] = {
    {"shape", "normal_src_over", case_shape_normal_src_over},
    {"shape", "knockout_transparent_source", case_shape_knockout_transparent_source},
    {"shape", "knockout_fractional_edge", case_shape_knockout_fractional_edge},
    {"shape", "stroke_object", case_shape_stroke_object},
    {"backdrop", "non_isolated_normal", case_backdrop_non_isolated_normal},
    {"backdrop", "knockout_restores_background", case_backdrop_knockout_restores_background},
    {"backdrop", "group_opacity", case_backdrop_group_opacity},
    {"backdrop", "fractional_clip_paint", case_backdrop_fractional_clip_paint},
    {"nesting", "subgroup_single_object", case_nesting_subgroup_single_object},
    {"nesting", "zero_opacity_subgroup", case_nesting_zero_opacity_subgroup},
    {"nesting", "deep_three_levels", case_nesting_deep_three_levels},
    {"nesting", "texture_paint", case_nesting_texture_paint},
    {"nesting", "non_isolated_backdrops", case_nesting_non_isolated_backdrops},
    {"state", "save_restore_draw", case_state_save_restore_draw},
    {"state", "restore_boundary", case_state_restore_boundary},
    {"state", "parent_path_preserved", case_state_parent_path_preserved},
    {"state", "invalid_args", case_state_invalid_args},
    {"state", "destroy_open_groups", case_state_destroy_open_groups},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
