/*
 * Tests for nested compositing groups (plutovg_canvas_begin_group /
 * plutovg_canvas_end_group).
 *
 * Every expected pixel is produced by an independent double precision
 * recurrence implementing the group math from the specification. The only
 * value borrowed from the library is the geometric coverage k, measured by
 * rendering the same geometry with an opaque paint on a separate reference
 * canvas (real rasterization stays in use; all compositing arithmetic below
 * is independent of the library implementation).
 */

#include "plutovg.h"
#include "task_support/check.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Pixel helpers                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    double r, g, b, a;
} rgba_d_t;

static rgba_d_t surface_pixel(plutovg_surface_t* surface, int x, int y)
{
    const uint32_t* row = (const uint32_t*)(plutovg_surface_get_data(surface)
        + y * plutovg_surface_get_stride(surface));
    uint32_t pixel = row[x];
    rgba_d_t out;
    out.a = ((pixel >> 24) & 0xff) / 255.0;
    out.r = ((pixel >> 16) & 0xff) / 255.0;
    out.g = ((pixel >> 8) & 0xff) / 255.0;
    out.b = (pixel & 0xff) / 255.0;
    return out;
}

static int channel_byte(double value)
{
    if(value < 0.0) value = 0.0;
    if(value > 1.0) value = 1.0;
    return (int)lround(value * 255.0);
}

static void fprintf_stderr_tag(const char* tag, int x, int y, rgba_d_t actual, rgba_d_t expected);

/* Compares one premultiplied pixel against the double reference. */
static int check_pixel(const char* tag, plutovg_surface_t* surface, int x, int y, rgba_d_t expected)
{
    rgba_d_t actual = surface_pixel(surface, x, y);
    int ok = 1;
    ok &= abs((int)lround(actual.a * 255.0) - channel_byte(expected.a)) <= 2;
    ok &= abs((int)lround(actual.r * 255.0) - channel_byte(expected.r)) <= 2;
    ok &= abs((int)lround(actual.g * 255.0) - channel_byte(expected.g)) <= 2;
    ok &= abs((int)lround(actual.b * 255.0) - channel_byte(expected.b)) <= 2;
    if(!ok) {
        fprintf_stderr_tag(tag, x, y, actual, expected);
    }
    return ok;
}

static void fprintf_stderr_tag(const char* tag, int x, int y, rgba_d_t actual, rgba_d_t expected)
{
    fprintf(stderr, "pixel mismatch %s (%d,%d) got (%.3f,%.3f,%.3f,%.3f) want (%.3f,%.3f,%.3f,%.3f)\n",
        tag, x, y, actual.r, actual.g, actual.b, actual.a,
        expected.r, expected.g, expected.b, expected.a);
}

/* ------------------------------------------------------------------ */
/* Independent double precision group reference                        */
/* ------------------------------------------------------------------ */

typedef struct {
    int width;
    int height;
    int knockout;
    double* backdrop; /* 4 per pixel, premultiplied normalized */
    double* color;    /* 4 per pixel */
    double* alpha;    /* 1 per pixel */
    double* shape;    /* 1 per pixel */
} ref_group_t;

static void ref_group_init(ref_group_t* g, int width, int height, int knockout,
    int isolated, const rgba_d_t* root_backdrop)
{
    size_t pixels = (size_t)width * height;
    g->width = width;
    g->height = height;
    g->knockout = knockout;
    g->backdrop = calloc(pixels * 4, sizeof(double));
    g->color = calloc(pixels * 4, sizeof(double));
    g->alpha = calloc(pixels, sizeof(double));
    g->shape = calloc(pixels, sizeof(double));
    if(!isolated && root_backdrop) {
        for(size_t i = 0; i < pixels; ++i) {
            g->backdrop[4 * i + 0] = root_backdrop[i].r;
            g->backdrop[4 * i + 1] = root_backdrop[i].g;
            g->backdrop[4 * i + 2] = root_backdrop[i].b;
            g->backdrop[4 * i + 3] = root_backdrop[i].a;
            g->color[4 * i + 0] = root_backdrop[i].r;
            g->color[4 * i + 1] = root_backdrop[i].g;
            g->color[4 * i + 2] = root_backdrop[i].b;
            g->color[4 * i + 3] = root_backdrop[i].a;
        }
    }
}

static void ref_group_destroy(ref_group_t* g)
{
    free(g->backdrop);
    free(g->color);
    free(g->alpha);
    free(g->shape);
    memset(g, 0, sizeof(*g));
}

/* Applies one object. k is coverage; src holds premultiplied s per pixel. */
static void ref_group_object(ref_group_t* g, const double* k, const double* src)
{
    size_t pixels = (size_t)g->width * g->height;
    for(size_t i = 0; i < pixels; ++i) {
        double ki = k[i];
        double sa = src[4 * i + 3];
        double* c = g->color + 4 * i;
        double* b = g->backdrop + 4 * i;
        if(g->knockout) {
            double kb = ki - sa;
            c[0] = src[4 * i + 0] + (1.0 - ki) * c[0] + kb * b[0];
            c[1] = src[4 * i + 1] + (1.0 - ki) * c[1] + kb * b[1];
            c[2] = src[4 * i + 2] + (1.0 - ki) * c[2] + kb * b[2];
            g->alpha[i] = sa + (1.0 - ki) * g->alpha[i];
        } else {
            double ia = 1.0 - sa;
            c[0] = src[4 * i + 0] + ia * c[0];
            c[1] = src[4 * i + 1] + ia * c[1];
            c[2] = src[4 * i + 2] + ia * c[2];
            g->alpha[i] = sa + ia * g->alpha[i];
        }
        g->shape[i] = ki + (1.0 - ki) * g->shape[i];
    }
}

/* Extracts S = C - (1 - A) B, applies opacity, returns contribution + shape. */
static void ref_group_finish(const ref_group_t* g, double opacity,
    double* contribution, double* out_shape)
{
    size_t pixels = (size_t)g->width * g->height;
    for(size_t i = 0; i < pixels; ++i) {
        double remain = 1.0 - g->alpha[i];
        contribution[4 * i + 0] = opacity * (g->color[4 * i + 0] - remain * g->backdrop[4 * i + 0]);
        contribution[4 * i + 1] = opacity * (g->color[4 * i + 1] - remain * g->backdrop[4 * i + 1]);
        contribution[4 * i + 2] = opacity * (g->color[4 * i + 2] - remain * g->backdrop[4 * i + 2]);
        contribution[4 * i + 3] = opacity * g->alpha[i];
        out_shape[i] = g->shape[i];
    }
}

static rgba_d_t src_over(rgba_d_t dst, rgba_d_t src)
{
    rgba_d_t out;
    out.r = src.r + (1.0 - src.a) * dst.r;
    out.g = src.g + (1.0 - src.a) * dst.g;
    out.b = src.b + (1.0 - src.a) * dst.b;
    out.a = src.a + (1.0 - src.a) * dst.a;
    return out;
}

/* ------------------------------------------------------------------ */
/* Coverage measurement: opaque reference render of the same geometry  */
/* ------------------------------------------------------------------ */

typedef void (*geometry_func_t)(plutovg_canvas_t* canvas, void* closure);

static void measure_coverage(int width, int height, geometry_func_t geometry,
    void* closure, double* coverage)
{
    plutovg_surface_t* surface = plutovg_surface_create(width, height);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    plutovg_canvas_set_rgb(canvas, 1, 1, 1);
    geometry(canvas, closure);
    size_t pixels = (size_t)width * height;
    for(size_t i = 0; i < pixels; ++i)
        coverage[i] = surface_pixel(surface, (int)(i % width), (int)(i / width)).a;
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
}

typedef struct {
    int use_clip;
    float clip_x, clip_y, clip_w, clip_h;
    float rect_x, rect_y, rect_w, rect_h;
} rect_geometry_t;

static void rect_geometry(plutovg_canvas_t* canvas, void* closure)
{
    const rect_geometry_t* geo = (const rect_geometry_t*)closure;
    if(geo->use_clip)
        plutovg_canvas_clip_rect(canvas, geo->clip_x, geo->clip_y, geo->clip_w, geo->clip_h);
    plutovg_canvas_fill_rect(canvas, geo->rect_x, geo->rect_y, geo->rect_w, geo->rect_h);
}

/* Builds premultiplied source pixels for a solid color paint. */
static void solid_source(int width, int height, const double* coverage,
    double color_r, double color_g, double color_b, double color_a,
    double canvas_opacity, double* src)
{
    size_t pixels = (size_t)width * height;
    for(size_t i = 0; i < pixels; ++i) {
        double a = color_a * canvas_opacity * coverage[i];
        src[4 * i + 0] = color_r * a;
        src[4 * i + 1] = color_g * a;
        src[4 * i + 2] = color_b * a;
        src[4 * i + 3] = a;
    }
}

/* ================================================================== */
/* shape group                                                         */
/* ================================================================== */

/* Knockout: a fully transparent object still removes earlier siblings;
 * a normal group keeps them. Antialiased coverage drives the knockout. */
static int case_shape_knockout_and_normal(void)
{
    const int w = 8, h = 2;
    rect_geometry_t geo1 = {0, 0, 0, 0, 0, 0, 0, w, h};
    rect_geometry_t geo2 = {0, 0, 0, 0, 0, 2.5f, 0, 3, h};
    double* k1 = calloc(w * h, sizeof(double));
    double* k2 = calloc(w * h, sizeof(double));
    measure_coverage(w, h, rect_geometry, &geo1, k1);
    measure_coverage(w, h, rect_geometry, &geo2, k2);

    double* s1 = calloc(w * h * 4, sizeof(double));
    double* s2 = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k1, 1, 0, 0, 1, 1, s1); /* opaque red */
    solid_source(w, h, k2, 0, 1, 0, 0, 1, s2); /* fully transparent green */

    for(int knockout = 0; knockout <= 1; ++knockout) {
        ref_group_t ref;
        ref_group_init(&ref, w, h, knockout, 1, NULL);
        ref_group_object(&ref, k1, s1);
        ref_group_object(&ref, k2, s2);
        double* contribution = calloc(w * h * 4, sizeof(double));
        double* out_shape = calloc(w * h, sizeof(double));
        ref_group_finish(&ref, 1.0, contribution, out_shape);

        plutovg_surface_t* surface = plutovg_surface_create(w, h);
        plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
        TASK_CHECK(plutovg_canvas_begin_group(canvas, true, knockout != 0, 1.0f));
        plutovg_canvas_set_rgb(canvas, 1, 0, 0);
        plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
        plutovg_canvas_set_rgba(canvas, 0, 1, 0, 0);
        plutovg_canvas_fill_rect(canvas, 2.5f, 0, 3, h);

        /* The parent target must stay untouched until end_group. */
        TASK_CHECK(check_pixel("shape:pending", surface, 2, 0, (rgba_d_t){0, 0, 0, 0}));
        TASK_CHECK(plutovg_canvas_end_group(canvas));

        for(int x = 0; x < w; ++x) {
            rgba_d_t expected = {
                contribution[4 * x + 0], contribution[4 * x + 1],
                contribution[4 * x + 2], contribution[4 * x + 3]
            };
            TASK_CHECK(check_pixel(knockout ? "shape:ko" : "shape:normal", surface, x, 0, expected));
        }

        if(knockout) {
            /* Interior of the transparent object is fully knocked out. */
            TASK_CHECK(check_pixel("shape:ko-center", surface, 3, 0, (rgba_d_t){0, 0, 0, 0}));
            /* Antialiased edge keeps (1 - k) of the red, k measured 0.5. */
            TASK_CHECK(fabs(k2[2] - 0.5) < 0.02);
            TASK_CHECK(check_pixel("shape:ko-edge", surface, 2, 0, (rgba_d_t){0.5, 0, 0, 0.5}));
            /* The shape accumulates even where the color alpha is zero. */
            TASK_CHECK(fabs(out_shape[3] - 1.0) < 1e-9);
        } else {
            /* The transparent object leaves the red sibling untouched. */
            TASK_CHECK(check_pixel("shape:normal-kept", surface, 3, 0, (rgba_d_t){1, 0, 0, 1}));
            TASK_CHECK(check_pixel("shape:normal-edge", surface, 2, 0, (rgba_d_t){1, 0, 0, 1}));
        }

        plutovg_canvas_destroy(canvas);
        plutovg_surface_destroy(surface);
        free(contribution);
        free(out_shape);
        ref_group_destroy(&ref);
    }

    free(k1);
    free(k2);
    free(s1);
    free(s2);
    return 0;
}

/* Every fill/stroke/paint call is one object; strokes use the same math. */
static int case_shape_stroke_object(void)
{
    const int w = 8, h = 4;
    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, true, 1.0f));
    plutovg_canvas_set_rgb(canvas, 1, 0, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    plutovg_canvas_set_rgba(canvas, 0, 0, 1, 0); /* transparent blue stroke */
    plutovg_canvas_set_line_width(canvas, 2);
    plutovg_canvas_new_path(canvas);
    plutovg_canvas_move_to(canvas, 0, 2);
    plutovg_canvas_line_to(canvas, w, 2);
    plutovg_canvas_stroke(canvas);
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    /* The stroke shape knocks the red out even though its alpha is zero. */
    TASK_CHECK(check_pixel("stroke:ko", surface, 4, 2, (rgba_d_t){0, 0, 0, 0}));
    TASK_CHECK(check_pixel("stroke:kept", surface, 4, 0, (rgba_d_t){1, 0, 0, 1}));
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}

/* ================================================================== */
/* backdrop group                                                      */
/* ================================================================== */

/* Non-isolated group snapshots an opaque backdrop; semitransparent source
 * extracts a clean contribution instead of blending twice. */
static int case_backdrop_semitransparent(void)
{
    const int w = 8, h = 2;
    rect_geometry_t geo = {0, 0, 0, 0, 0, 0, 0, 4, h};
    double* k = calloc(w * h, sizeof(double));
    measure_coverage(w, h, rect_geometry, &geo, k);
    double* s = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k, 1, 0, 0, 0.5, 1, s);

    rgba_d_t* root = calloc(w * h, sizeof(rgba_d_t));
    for(int i = 0; i < w * h; ++i)
        root[i] = (rgba_d_t){0, 0, 1, 1}; /* opaque blue */

    ref_group_t ref;
    ref_group_init(&ref, w, h, 0, 0, root);
    ref_group_object(&ref, k, s);
    double* contribution = calloc(w * h * 4, sizeof(double));
    double* out_shape = calloc(w * h, sizeof(double));
    ref_group_finish(&ref, 1.0, contribution, out_shape);

    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    plutovg_surface_clear(surface, &(plutovg_color_t){0, 0, 1, 1});
    TASK_CHECK(plutovg_canvas_begin_group(canvas, false, false, 1.0f));
    plutovg_canvas_set_rgba(canvas, 1, 0, 0, 0.5f);
    plutovg_canvas_fill_rect(canvas, 0, 0, 4, h);
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    for(int x = 0; x < w; ++x) {
        rgba_d_t expected;
        if(x < 4) {
            rgba_d_t src = {contribution[4 * x + 0], contribution[4 * x + 1],
                contribution[4 * x + 2], contribution[4 * x + 3]};
            expected = src_over(root[x], src);
        } else {
            expected = root[x];
        }
        TASK_CHECK(check_pixel("backdrop:half", surface, x, 0, expected));
    }
    /* Explicit analytic result: red 0.5 over blue gives (0.5, 0, 0.5). */
    TASK_CHECK(check_pixel("backdrop:purple", surface, 1, 0, (rgba_d_t){0.5, 0, 0.5, 1}));
    TASK_CHECK(check_pixel("backdrop:untouched", surface, 6, 0, (rgba_d_t){0, 0, 1, 1}));

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    free(k);
    free(s);
    free(root);
    free(contribution);
    free(out_shape);
    ref_group_destroy(&ref);
    return 0;
}

/* A zero-opacity subgroup contributes nothing and leaves the backdrop. */
static int case_backdrop_zero_opacity_subgroup(void)
{
    const int w = 6, h = 2;
    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    plutovg_surface_clear(surface, &(plutovg_color_t){0, 0, 1, 1});
    TASK_CHECK(plutovg_canvas_begin_group(canvas, false, false, 1.0f));
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 0.0f));
    plutovg_canvas_set_rgb(canvas, 1, 0, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    TASK_CHECK(plutovg_canvas_end_group(canvas));
    TASK_CHECK(plutovg_canvas_end_group(canvas));
    for(int x = 0; x < w; ++x)
        TASK_CHECK(check_pixel("backdrop:zero", surface, x, 0, (rgba_d_t){0, 0, 1, 1}));
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}

/* Non-isolated knockout restores the backdrop where later shapes cover. */
static int case_backdrop_knockout_restores(void)
{
    const int w = 6, h = 2;
    rect_geometry_t geo1 = {0, 0, 0, 0, 0, 0, 0, w, h};
    rect_geometry_t geo2 = {0, 0, 0, 0, 0, 2, 0, 3, h};
    double* k1 = calloc(w * h, sizeof(double));
    double* k2 = calloc(w * h, sizeof(double));
    measure_coverage(w, h, rect_geometry, &geo1, k1);
    measure_coverage(w, h, rect_geometry, &geo2, k2);
    double* s1 = calloc(w * h * 4, sizeof(double));
    double* s2 = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k1, 1, 0, 0, 1, 1, s1);
    solid_source(w, h, k2, 0, 1, 0, 0, 1, s2);

    rgba_d_t* root = calloc(w * h, sizeof(rgba_d_t));
    for(int i = 0; i < w * h; ++i)
        root[i] = (rgba_d_t){0, 0, 1, 1};

    ref_group_t ref;
    ref_group_init(&ref, w, h, 1, 0, root);
    ref_group_object(&ref, k1, s1);
    ref_group_object(&ref, k2, s2);
    double* contribution = calloc(w * h * 4, sizeof(double));
    double* out_shape = calloc(w * h, sizeof(double));
    ref_group_finish(&ref, 1.0, contribution, out_shape);

    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    plutovg_surface_clear(surface, &(plutovg_color_t){0, 0, 1, 1});
    TASK_CHECK(plutovg_canvas_begin_group(canvas, false, true, 1.0f));
    plutovg_canvas_set_rgb(canvas, 1, 0, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    plutovg_canvas_set_rgba(canvas, 0, 1, 0, 0);
    plutovg_canvas_fill_rect(canvas, 2, 0, 3, h);
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    for(int x = 0; x < w; ++x) {
        rgba_d_t src = {contribution[4 * x + 0], contribution[4 * x + 1],
            contribution[4 * x + 2], contribution[4 * x + 3]};
        TASK_CHECK(check_pixel("backdrop:ko", surface, x, 0, src_over(root[x], src)));
    }
    /* Knocked region shows the backdrop blue again, not transparency. */
    TASK_CHECK(check_pixel("backdrop:ko-restore", surface, 3, 0, (rgba_d_t){0, 0, 1, 1}));
    TASK_CHECK(check_pixel("backdrop:ko-red", surface, 0, 0, (rgba_d_t){1, 0, 0, 1}));

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    free(k1);
    free(k2);
    free(s1);
    free(s2);
    free(root);
    free(contribution);
    free(out_shape);
    ref_group_destroy(&ref);
    return 0;
}

/* ================================================================== */
/* nesting group                                                       */
/* ================================================================== */

/* A subgroup is published as one object: its internal knockout never
 * reaches the primitives of the parent group. */
static int case_nesting_subgroup_single_object(void)
{
    const int w = 8, h = 2;
    /* Outer reference: blue full object, then one subgroup object. */
    rect_geometry_t full = {0, 0, 0, 0, 0, 0, 0, w, h};
    rect_geometry_t half = {0, 0, 0, 0, 0, 0, 0, 4, h};
    rect_geometry_t ko_rect = {0, 0, 0, 0, 0, 2, 0, 4, h};
    double* k_full = calloc(w * h, sizeof(double));
    double* k_half = calloc(w * h, sizeof(double));
    double* k_ko = calloc(w * h, sizeof(double));
    measure_coverage(w, h, rect_geometry, &full, k_full);
    measure_coverage(w, h, rect_geometry, &half, k_half);
    measure_coverage(w, h, rect_geometry, &ko_rect, k_ko);

    /* Inner knockout group: opaque red then transparent green. */
    ref_group_t inner;
    ref_group_init(&inner, w, h, 1, 1, NULL);
    double* s_red = calloc(w * h * 4, sizeof(double));
    double* s_clear = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k_half, 1, 0, 0, 1, 1, s_red);
    solid_source(w, h, k_ko, 0, 1, 0, 0, 1, s_clear);
    ref_group_object(&inner, k_half, s_red);
    ref_group_object(&inner, k_ko, s_clear);
    double* inner_s = calloc(w * h * 4, sizeof(double));
    double* inner_k = calloc(w * h, sizeof(double));
    ref_group_finish(&inner, 1.0, inner_s, inner_k);

    /* Outer normal isolated group. */
    ref_group_t outer;
    ref_group_init(&outer, w, h, 0, 1, NULL);
    double* s_blue = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k_full, 0, 0, 1, 1, 1, s_blue);
    ref_group_object(&outer, k_full, s_blue);
    ref_group_object(&outer, inner_k, inner_s);
    double* outer_s = calloc(w * h * 4, sizeof(double));
    double* outer_k = calloc(w * h, sizeof(double));
    ref_group_finish(&outer, 1.0, outer_s, outer_k);

    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 1.0f));
    plutovg_canvas_set_rgb(canvas, 0, 0, 1);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, true, 1.0f));
    plutovg_canvas_set_rgb(canvas, 1, 0, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, 4, h);
    plutovg_canvas_set_rgba(canvas, 0, 1, 0, 0);
    plutovg_canvas_fill_rect(canvas, 2, 0, 4, h);
    TASK_CHECK(plutovg_canvas_end_group(canvas));
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    for(int x = 0; x < w; ++x) {
        rgba_d_t expected = {outer_s[4 * x + 0], outer_s[4 * x + 1],
            outer_s[4 * x + 2], outer_s[4 * x + 3]};
        TASK_CHECK(check_pixel("nesting:single", surface, x, 0, expected));
    }
    /* Red where the subgroup is opaque; parent blue survives the internal
     * knockout because the subgroup arrived as a single object. */
    TASK_CHECK(check_pixel("nesting:red", surface, 0, 0, (rgba_d_t){1, 0, 0, 1}));
    TASK_CHECK(check_pixel("nesting:blue-survives", surface, 2, 0, (rgba_d_t){0, 0, 1, 1}));
    TASK_CHECK(check_pixel("nesting:blue-plain", surface, 6, 0, (rgba_d_t){0, 0, 1, 1}));

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    free(k_full); free(k_half); free(k_ko);
    free(s_red); free(s_clear); free(s_blue);
    free(inner_s); free(inner_k); free(outer_s); free(outer_k);
    ref_group_destroy(&inner);
    ref_group_destroy(&outer);
    return 0;
}

/* Deep nesting with fractional opacities stays within 2/255 of the double
 * recurrence (no repeated byte quantization along the way). */
static int case_nesting_deep_opacity(void)
{
    const int w = 6, h = 2;
    rect_geometry_t geo = {0, 0, 0, 0, 0, 0, 0, w, h};
    double* k = calloc(w * h, sizeof(double));
    measure_coverage(w, h, rect_geometry, &geo, k);

    /* Leaf group: one red object. */
    ref_group_t leaf, middle, top;
    ref_group_init(&leaf, w, h, 0, 1, NULL);
    double* s_red = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k, 1, 0, 0, 1, 1, s_red);
    ref_group_object(&leaf, k, s_red);
    double* leaf_s = calloc(w * h * 4, sizeof(double));
    double* leaf_k = calloc(w * h, sizeof(double));
    ref_group_finish(&leaf, 0.5, leaf_s, leaf_k);

    ref_group_init(&middle, w, h, 0, 1, NULL);
    ref_group_object(&middle, leaf_k, leaf_s);
    double* mid_s = calloc(w * h * 4, sizeof(double));
    double* mid_k = calloc(w * h, sizeof(double));
    ref_group_finish(&middle, 0.5, mid_s, mid_k);

    ref_group_init(&top, w, h, 0, 1, NULL);
    ref_group_object(&top, mid_k, mid_s);
    double* top_s = calloc(w * h * 4, sizeof(double));
    double* top_k = calloc(w * h, sizeof(double));
    ref_group_finish(&top, 0.5, top_s, top_k);

    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 0.5f));
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 0.5f));
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 0.5f));
    plutovg_canvas_set_rgb(canvas, 1, 0, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    TASK_CHECK(plutovg_canvas_end_group(canvas));
    TASK_CHECK(plutovg_canvas_end_group(canvas));
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    for(int x = 0; x < w; ++x) {
        rgba_d_t expected = {top_s[4 * x + 0], 0, 0, top_s[4 * x + 3]};
        TASK_CHECK(check_pixel("nesting:deep", surface, x, 0, expected));
    }
    /* 0.5^3 = 0.125 effective alpha. */
    TASK_CHECK(check_pixel("nesting:deep-alpha", surface, 3, 0, (rgba_d_t){0.125, 0, 0, 0.125}));

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    free(k); free(s_red);
    free(leaf_s); free(leaf_k); free(mid_s); free(mid_k); free(top_s); free(top_k);
    ref_group_destroy(&leaf);
    ref_group_destroy(&middle);
    ref_group_destroy(&top);
    return 0;
}

/* Parent knockout uses the subgroup shape, not its (smaller) alpha. */
static int case_nesting_parent_knockout(void)
{
    const int w = 6, h = 2;
    rect_geometry_t full = {0, 0, 0, 0, 0, 0, 0, w, h};
    rect_geometry_t half = {0, 0, 0, 0, 0, 0, 0, 4, h};
    double* k_full = calloc(w * h, sizeof(double));
    double* k_half = calloc(w * h, sizeof(double));
    measure_coverage(w, h, rect_geometry, &full, k_full);
    measure_coverage(w, h, rect_geometry, &half, k_half);

    /* Child normal group holds one red object at alpha 0.5. */
    ref_group_t child;
    ref_group_init(&child, w, h, 0, 1, NULL);
    double* s_half = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k_half, 1, 0, 0, 0.5, 1, s_half);
    ref_group_object(&child, k_half, s_half);
    double* child_s = calloc(w * h * 4, sizeof(double));
    double* child_k = calloc(w * h, sizeof(double));
    ref_group_finish(&child, 1.0, child_s, child_k);

    ref_group_t parent;
    ref_group_init(&parent, w, h, 1, 1, NULL);
    double* s_green = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k_full, 0, 1, 0, 1, 1, s_green);
    ref_group_object(&parent, k_full, s_green);
    ref_group_object(&parent, child_k, child_s);
    double* parent_s = calloc(w * h * 4, sizeof(double));
    double* parent_k = calloc(w * h, sizeof(double));
    ref_group_finish(&parent, 1.0, parent_s, parent_k);

    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, true, 1.0f));
    plutovg_canvas_set_rgb(canvas, 0, 1, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 1.0f));
    plutovg_canvas_set_rgba(canvas, 1, 0, 0, 0.5f);
    plutovg_canvas_fill_rect(canvas, 0, 0, 4, h);
    TASK_CHECK(plutovg_canvas_end_group(canvas));
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    for(int x = 0; x < w; ++x) {
        rgba_d_t expected = {parent_s[4 * x + 0], parent_s[4 * x + 1],
            parent_s[4 * x + 2], parent_s[4 * x + 3]};
        TASK_CHECK(check_pixel("nesting:parent-ko", surface, x, 0, expected));
    }
    /* Inside the child shape the green sibling is fully knocked out even
     * though the child alpha is only 0.5. */
    TASK_CHECK(check_pixel("nesting:ko-red", surface, 1, 0, (rgba_d_t){0.5, 0, 0, 0.5}));
    TASK_CHECK(check_pixel("nesting:ko-green", surface, 5, 0, (rgba_d_t){0, 1, 0, 1}));

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    free(k_full); free(k_half); free(s_half); free(s_green);
    free(child_s); free(child_k); free(parent_s); free(parent_k);
    ref_group_destroy(&child);
    ref_group_destroy(&parent);
    return 0;
}

/* Nested non-isolated groups: the inner backdrop must be a snapshot of the
 * parent group's current target (its accumulated color plane), combined with
 * knockout on both levels and a semitransparent source. */
static int case_nesting_nonisolated_backdrop(void)
{
    const int w = 6, h = 2;
    rect_geometry_t full = {0, 0, 0, 0, 0, 0, 0, w, h};
    double* k = calloc(w * h, sizeof(double));
    measure_coverage(w, h, rect_geometry, &full, k);

    rgba_d_t* root = calloc(w * h, sizeof(rgba_d_t));
    for(int i = 0; i < w * h; ++i)
        root[i] = (rgba_d_t){0, 0, 1, 1}; /* opaque blue */

    /* Outer non-isolated knockout group, backdrop is the blue root. */
    ref_group_t outer;
    ref_group_init(&outer, w, h, 1, 0, root);
    double* s_red = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k, 1, 0, 0, 1, 1, s_red);
    ref_group_object(&outer, k, s_red);

    /* The inner group snapshots the outer target, which now holds red. */
    rgba_d_t* outer_target = calloc(w * h, sizeof(rgba_d_t));
    for(int i = 0; i < w * h; ++i)
        outer_target[i] = (rgba_d_t){outer.color[4 * i + 0], outer.color[4 * i + 1],
            outer.color[4 * i + 2], outer.color[4 * i + 3]};

    ref_group_t inner;
    ref_group_init(&inner, w, h, 1, 0, outer_target);
    double* s_white = calloc(w * h * 4, sizeof(double));
    solid_source(w, h, k, 1, 1, 1, 0.5, 1, s_white);
    ref_group_object(&inner, k, s_white);
    double* inner_s = calloc(w * h * 4, sizeof(double));
    double* inner_k = calloc(w * h, sizeof(double));
    ref_group_finish(&inner, 1.0, inner_s, inner_k);
    ref_group_object(&outer, inner_k, inner_s);

    double* outer_s = calloc(w * h * 4, sizeof(double));
    double* outer_k = calloc(w * h, sizeof(double));
    ref_group_finish(&outer, 1.0, outer_s, outer_k);

    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    plutovg_surface_clear(surface, &(plutovg_color_t){0, 0, 1, 1});
    TASK_CHECK(plutovg_canvas_begin_group(canvas, false, true, 1.0f));
    plutovg_canvas_set_rgb(canvas, 1, 0, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, false, true, 1.0f));
    plutovg_canvas_set_rgba(canvas, 1, 1, 1, 0.5f);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    TASK_CHECK(plutovg_canvas_end_group(canvas));
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    for(int x = 0; x < w; ++x) {
        rgba_d_t src = {outer_s[4 * x + 0], outer_s[4 * x + 1],
            outer_s[4 * x + 2], outer_s[4 * x + 3]};
        TASK_CHECK(check_pixel("nesting:nonisolated", surface, x, 0, src_over(root[x], src)));
    }

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    free(k); free(root); free(outer_target);
    free(s_red); free(s_white);
    free(inner_s); free(inner_k); free(outer_s); free(outer_k);
    ref_group_destroy(&inner);
    ref_group_destroy(&outer);
    return 0;
}

/* ================================================================== */
/* state group                                                         */
/* ================================================================== */
static int case_state_path_and_restore(void)
{
    const int w = 6, h = 4;
    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    plutovg_canvas_set_rgb(canvas, 1, 0, 0);
    plutovg_canvas_set_opacity(canvas, 0.75f);
    plutovg_canvas_move_to(canvas, 3, 3);
    plutovg_canvas_line_to(canvas, 5, 5);
    const plutovg_path_element_t* parent_elements = NULL;
    int parent_count = plutovg_path_get_elements(plutovg_canvas_get_path(canvas), &parent_elements);
    TASK_CHECK(parent_count > 0);

    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 1.0f));
    TASK_CHECK(plutovg_canvas_get_path(canvas) != NULL);
    const plutovg_path_element_t* inner_elements = NULL;
    TASK_CHECK(plutovg_path_get_elements(plutovg_canvas_get_path(canvas), &inner_elements) == 0);

    /* Inherited state. */
    plutovg_color_t color;
    plutovg_canvas_get_paint(canvas, &color);
    TASK_CHECK(fabsf(color.r - 1.0f) < 1e-6 && fabsf(plutovg_canvas_get_opacity(canvas) - 0.75f) < 1e-6);

    plutovg_canvas_save(canvas);
    plutovg_canvas_set_rgb(canvas, 0, 0, 1);
    plutovg_canvas_set_opacity(canvas, 0.25f);
    plutovg_canvas_get_paint(canvas, &color);
    TASK_CHECK(fabsf(color.b - 1.0f) < 1e-6);
    plutovg_canvas_restore(canvas);
    plutovg_canvas_get_paint(canvas, &color);
    TASK_CHECK(fabsf(color.r - 1.0f) < 1e-6);
    TASK_CHECK(fabsf(plutovg_canvas_get_opacity(canvas) - 0.75f) < 1e-6);

    /* A restore at the boundary is a no-op and must not escape the group. */
    plutovg_canvas_restore(canvas);
    plutovg_canvas_get_paint(canvas, &color);
    TASK_CHECK(fabsf(color.r - 1.0f) < 1e-6);

    plutovg_canvas_set_rgb(canvas, 0, 1, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, 2, h);
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    /* Parent path and state restored. */
    TASK_CHECK(plutovg_path_get_elements(plutovg_canvas_get_path(canvas), &parent_elements) == parent_count);
    float px, py;
    plutovg_canvas_get_current_point(canvas, &px, &py);
    TASK_CHECK(fabsf(px - 5.0f) < 1e-6 && fabsf(py - 5.0f) < 1e-6);
    plutovg_canvas_get_paint(canvas, &color);
    TASK_CHECK(fabsf(color.r - 1.0f) < 1e-6 && fabsf(color.g) < 1e-6);
    TASK_CHECK(fabsf(plutovg_canvas_get_opacity(canvas) - 0.75f) < 1e-6);

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}

/* Unmatched saves and state edits inside a group are discarded on end. */
static int case_state_unmatched_save_dropped(void)
{
    const int w = 4, h = 4;
    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    plutovg_canvas_set_rgb(canvas, 1, 0, 0);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 1.0f));
    plutovg_canvas_save(canvas);
    plutovg_canvas_save(canvas);
    plutovg_canvas_set_rgb(canvas, 0, 0, 1);
    plutovg_canvas_set_opacity(canvas, 0.1f);
    plutovg_canvas_set_operator(canvas, PLUTOVG_OPERATOR_XOR);
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    plutovg_color_t color;
    plutovg_canvas_get_paint(canvas, &color);
    TASK_CHECK(fabsf(color.r - 1.0f) < 1e-6 && fabsf(color.b) < 1e-6);
    TASK_CHECK(fabsf(plutovg_canvas_get_opacity(canvas) - 1.0f) < 1e-6);
    TASK_CHECK(plutovg_canvas_get_operator(canvas) == PLUTOVG_OPERATOR_SRC_OVER);

    /* Drawing after the group follows the restored parent state. */
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    TASK_CHECK(check_pixel("state:restored", surface, 0, 0, (rgba_d_t){1, 0, 0, 1}));
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}

/* Invalid begin arguments leave the canvas untouched; end requires a group. */
static int case_state_validation(void)
{
    const int w = 4, h = 4;
    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    plutovg_canvas_set_operator(canvas, PLUTOVG_OPERATOR_SRC);
    plutovg_canvas_set_opacity(canvas, 0.5f);

    float bad[] = {NAN, INFINITY, -INFINITY, -0.1f, 1.1f};
    for(size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        TASK_CHECK(!plutovg_canvas_begin_group(canvas, true, true, bad[i]));
        TASK_CHECK(plutovg_canvas_get_operator(canvas) == PLUTOVG_OPERATOR_SRC);
        TASK_CHECK(fabsf(plutovg_canvas_get_opacity(canvas) - 0.5f) < 1e-6);
    }
    TASK_CHECK(!plutovg_canvas_end_group(canvas));
    TASK_CHECK(check_pixel("state:untouched", surface, 0, 0, (rgba_d_t){0, 0, 0, 0}));

    /* A valid pair still works after the rejected calls. */
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 0.0f));
    TASK_CHECK(plutovg_canvas_end_group(canvas));
    TASK_CHECK(!plutovg_canvas_end_group(canvas));

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}

/* Fractional clip plus a texture paint inside a group. */
static int case_state_clip_texture(void)
{
    const int w = 8, h = 4;
    plutovg_surface_t* texture_surface = plutovg_surface_create(2, 2);
    uint32_t* texels = (uint32_t*)plutovg_surface_get_data(texture_surface);
    texels[0] = 0xffff0000u; /* red */
    texels[1] = 0xff00ff00u; /* green */
    texels[2] = 0xff0000ffu; /* blue */
    texels[3] = 0xffffffffu; /* white */

    rect_geometry_t geo = {1, 2.5f, 0, 4, h, 0, 0, w, h};
    double* k = calloc(w * h, sizeof(double));
    measure_coverage(w, h, rect_geometry, &geo, k);

    /* Reference source: tiled opaque texture, opacity 1, coverage from clip. */
    double* s = calloc(w * h * 4, sizeof(double));
    for(int y = 0; y < h; ++y) {
        for(int x = 0; x < w; ++x) {
            rgba_d_t texel = surface_pixel(texture_surface, x % 2, y % 2);
            size_t i = y * w + x;
            s[4 * i + 0] = texel.r * k[i];
            s[4 * i + 1] = texel.g * k[i];
            s[4 * i + 2] = texel.b * k[i];
            s[4 * i + 3] = k[i];
        }
    }

    ref_group_t ref;
    ref_group_init(&ref, w, h, 0, 1, NULL);
    ref_group_object(&ref, k, s);
    double* contribution = calloc(w * h * 4, sizeof(double));
    double* out_shape = calloc(w * h, sizeof(double));
    ref_group_finish(&ref, 1.0, contribution, out_shape);

    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 1.0f));
    plutovg_canvas_clip_rect(canvas, 2.5f, 0, 4, h);
    plutovg_canvas_set_texture(canvas, texture_surface, PLUTOVG_TEXTURE_TYPE_TILED, 1, NULL);
    plutovg_surface_destroy(texture_surface); /* retained by the paint */
    plutovg_canvas_paint(canvas);
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    for(int y = 0; y < h; ++y) {
        for(int x = 0; x < w; ++x) {
            size_t i = y * w + x;
            rgba_d_t expected = {contribution[4 * i + 0], contribution[4 * i + 1],
                contribution[4 * i + 2], contribution[4 * i + 3]};
            TASK_CHECK(check_pixel("state:texture", surface, x, y, expected));
        }
    }
    /* Fractional clip edge: half covered texel, no second clip multiply. */
    TASK_CHECK(fabs(k[2] - 0.5) < 0.02);
    TASK_CHECK(check_pixel("state:texture-edge", surface, 2, 0, (rgba_d_t){0.5, 0, 0, 0.5}));
    TASK_CHECK(check_pixel("state:texture-out", surface, 0, 0, (rgba_d_t){0, 0, 0, 0}));

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    free(k);
    free(s);
    free(contribution);
    free(out_shape);
    ref_group_destroy(&ref);
    return 0;
}

/* Save/restore followed by drawing inside a group, then a gradient object. */
static int case_state_save_restore_gradient(void)
{
    const int w = 6, h = 2;
    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, false, 1.0f));
    plutovg_canvas_save(canvas);
    plutovg_canvas_set_rgb(canvas, 0, 0, 1);
    plutovg_canvas_restore(canvas);
    /* Restored color is the default black. */
    plutovg_canvas_fill_rect(canvas, 0, 0, 2, h);

    plutovg_gradient_stop_t stops[2] = {
        {0.0f, PLUTOVG_MAKE_COLOR(1, 0, 0, 1)},
        {1.0f, PLUTOVG_MAKE_COLOR(1, 1, 0, 1)}
    };
    plutovg_canvas_set_linear_gradient(canvas, 2, 0, 6, 0, PLUTOVG_SPREAD_METHOD_PAD, stops, 2, NULL);
    plutovg_canvas_fill_rect(canvas, 2, 0, 4, h);
    TASK_CHECK(plutovg_canvas_end_group(canvas));

    TASK_CHECK(check_pixel("state:black", surface, 0, 0, (rgba_d_t){0, 0, 0, 1}));

    /* Independent continuous gradient reference: red stays 1, green ramps
     * linearly with the pixel-center parameter t. */
    for(int x = 2; x < w; ++x) {
        double t = ((x + 0.5) - 2.0) / (6.0 - 2.0);
        if(t < 0.0) t = 0.0;
        if(t > 1.0) t = 1.0;
        rgba_d_t expected = {1.0, t, 0.0, 1.0};
        TASK_CHECK(check_pixel("state:gradient", surface, x, 0, expected));
    }

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}

/* Destroying a canvas with open groups only frees resources, publishing
 * nothing. */
static int case_state_open_group_destroy(void)
{
    const int w = 4, h = 4;
    plutovg_surface_t* surface = plutovg_surface_create(w, h);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, true, true, 1.0f));
    plutovg_canvas_set_rgb(canvas, 1, 0, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    TASK_CHECK(plutovg_canvas_begin_group(canvas, false, false, 0.5f));
    plutovg_canvas_save(canvas);
    plutovg_canvas_set_rgb(canvas, 0, 1, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, w, h);
    plutovg_canvas_destroy(canvas);
    /* Nothing was published to the parent target. */
    TASK_CHECK(check_pixel("state:destroy", surface, 0, 0, (rgba_d_t){0, 0, 0, 0}));
    plutovg_surface_destroy(surface);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"shape", "knockout_and_normal", case_shape_knockout_and_normal},
    {"shape", "stroke_object", case_shape_stroke_object},

    {"backdrop", "semitransparent", case_backdrop_semitransparent},
    {"backdrop", "zero_opacity_subgroup", case_backdrop_zero_opacity_subgroup},
    {"backdrop", "knockout_restores", case_backdrop_knockout_restores},

    {"nesting", "subgroup_single_object", case_nesting_subgroup_single_object},
    {"nesting", "deep_opacity", case_nesting_deep_opacity},
    {"nesting", "parent_knockout", case_nesting_parent_knockout},
    {"nesting", "nonisolated_backdrop", case_nesting_nonisolated_backdrop},

    {"state", "path_and_restore", case_state_path_and_restore},
    {"state", "unmatched_save_dropped", case_state_unmatched_save_dropped},
    {"state", "validation", case_state_validation},
    {"state", "clip_texture", case_state_clip_texture},
    {"state", "save_restore_gradient", case_state_save_restore_gradient},
    {"state", "open_group_destroy", case_state_open_group_destroy},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
