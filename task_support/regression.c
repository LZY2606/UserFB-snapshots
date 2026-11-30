/*
 * Regression tests for the OKLCH perceptual gradient brushes and for the
 * legacy sRGB gradient path they must coexist with.
 */

#include "check.h"
#include "plutovg.h"
#include "plutovg-gradient-colors.h"

#include <math.h>
#include <stdint.h>

#define ARRAY_LEN(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define PIXEL_ALPHA(p) (((p) >> 24) & 0xFF)
#define PIXEL_RED(p) (((p) >> 16) & 0xFF)
#define PIXEL_GREEN(p) (((p) >> 8) & 0xFF)
#define PIXEL_BLUE(p) ((p) & 0xFF)

typedef struct {
    int width;
    int height;
    plutovg_surface_t* surface;
    uint32_t* pixels;
} raster_t;

static void raster_init(raster_t* raster, int width, int height)
{
    raster->width = width;
    raster->height = height;
    raster->surface = plutovg_surface_create(width, height);
    raster->pixels = (uint32_t*)plutovg_surface_get_data(raster->surface);
}

static void raster_destroy(raster_t* raster)
{
    plutovg_surface_destroy(raster->surface);
}

static uint32_t raster_at(const raster_t* raster, int x, int y)
{
    return raster->pixels[y * (plutovg_surface_get_stride(raster->surface) / 4) + x];
}

static plutovg_paint_t* create_linear_paint(const plutovg_gradient_stop_t* stops, int nstops, int oklch, int long_arc,
                                            plutovg_spread_method_t spread, float x1, float x2)
{
    return oklch
        ? plutovg_paint_create_linear_gradient_oklch(x1, 0.f, x2, 0.f, spread, stops, nstops, NULL, long_arc)
        : plutovg_paint_create_linear_gradient(x1, 0.f, x2, 0.f, spread, stops, nstops, NULL);
}

static uint32_t render_linear(const plutovg_gradient_stop_t* stops, int nstops, int oklch, int long_arc,
                              plutovg_spread_method_t spread, float x1, float x2, int width, int height,
                              float opacity)
{
    raster_t raster;
    raster_init(&raster, width, height);
    plutovg_canvas_t* canvas = plutovg_canvas_create(raster.surface);
    plutovg_paint_t* paint = create_linear_paint(stops, nstops, oklch, long_arc, spread, x1, x2);
    plutovg_canvas_set_paint(canvas, paint);
    plutovg_canvas_set_opacity(canvas, opacity);
    plutovg_canvas_paint(canvas);
    uint32_t pixel = raster_at(&raster, width / 2, height / 2);
    plutovg_paint_destroy(paint);
    plutovg_canvas_destroy(canvas);
    raster_destroy(&raster);
    return pixel;
}

static uint32_t render_radial(const plutovg_gradient_stop_t* stops, int nstops, int oklch, int long_arc, float radius)
{
    raster_t raster;
    raster_init(&raster, 9, 9);
    plutovg_canvas_t* canvas = plutovg_canvas_create(raster.surface);
    plutovg_paint_t* paint = oklch
        ? plutovg_paint_create_radial_gradient_oklch(4.5f, 4.5f, radius, 4.5f, 4.5f, 0.f, PLUTOVG_SPREAD_METHOD_PAD, stops, nstops, NULL, long_arc)
        : plutovg_paint_create_radial_gradient(4.5f, 4.5f, radius, 4.5f, 4.5f, 0.f, PLUTOVG_SPREAD_METHOD_PAD, stops, nstops, NULL);
    plutovg_canvas_set_paint(canvas, paint);
    plutovg_canvas_paint(canvas);
    /* Center is (4.5, 4.5); pixel (2, 4) sits exactly radius/2 away, at the
       midpoint of the radial gradient. */
    uint32_t pixel = raster_at(&raster, 2, 4);
    plutovg_paint_destroy(paint);
    plutovg_canvas_destroy(canvas);
    raster_destroy(&raster);
    return pixel;
}

/* Opaque red -> opaque blue: OKLCH keeps chroma through the turn instead of
   desaturating to gray, so at least one of red/blue survives at the middle. */
static int case_arc_midpoint_keeps_chroma(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 0, 0, 1}}, {1.f, {0, 0, 1, 1}}};
    uint32_t pixel = render_linear(stops, ARRAY_LEN(stops), 1, 0, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 9.f, 9, 9, 1.f);
    TASK_CHECK(PIXEL_RED(pixel) > 150 || PIXEL_BLUE(pixel) > 150);
    TASK_CHECK(PIXEL_GREEN(pixel) < 40);
    return 0;
}

/* Same source palette, two different arcs: the drawing must differ. The short
   arc from yellow to blue passes through blue-violet (red ~0, blue present),
   the long arc wraps through orange (red high, green/blue low). */
static int case_arc_direction_changes_drawing(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 1, 0, 1}}, {1.f, {0, 0, 1, 1}}};
    uint32_t short_arc = render_linear(stops, ARRAY_LEN(stops), 1, 0, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 9.f, 9, 9, 1.f);
    uint32_t long_arc = render_linear(stops, ARRAY_LEN(stops), 1, 1, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 9.f, 9, 9, 1.f);
    TASK_CHECK(short_arc != long_arc);
    TASK_CHECK(PIXEL_ALPHA(short_arc) == 255 && PIXEL_ALPHA(long_arc) == 255);
    TASK_CHECK(PIXEL_RED(short_arc) < 40);
    TASK_CHECK(PIXEL_GREEN(short_arc) > 150);
    TASK_CHECK(PIXEL_BLUE(short_arc) > 150);
    TASK_CHECK(PIXEL_RED(long_arc) > 200);
    TASK_CHECK(PIXEL_GREEN(long_arc) < 100);
    TASK_CHECK(PIXEL_BLUE(long_arc) > PIXEL_RED(short_arc));
    return 0;
}

/* The radial brush honours the same option bits as the linear brush. */
static int case_radial_arc_direction(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 1, 0, 1}}, {1.f, {0, 0, 1, 1}}};
    uint32_t short_arc = render_radial(stops, ARRAY_LEN(stops), 1, 0, 4.5f);
    uint32_t long_arc = render_radial(stops, ARRAY_LEN(stops), 1, 1, 4.5f);
    TASK_CHECK(short_arc != long_arc);
    TASK_CHECK(PIXEL_RED(short_arc) < 40);
    TASK_CHECK(PIXEL_GREEN(short_arc) > 150);
    TASK_CHECK(PIXEL_BLUE(short_arc) > 150);
    TASK_CHECK(PIXEL_RED(long_arc) > 200);
    TASK_CHECK(PIXEL_GREEN(long_arc) < 100);
    return 0;
}

/* A gray stop has no hue of its own; it must borrow the colored neighbor so
   the midpoint stays blue-ish rather than drifting through another hue. */
static int case_arc_borrows_hue_from_colored_endpoint(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {0.5f, 0.5f, 0.5f, 1}}, {1.f, {0, 0, 1, 1}}};
    uint32_t pixel = render_linear(stops, ARRAY_LEN(stops), 1, 0, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 9.f, 9, 9, 1.f);
    TASK_CHECK(PIXEL_BLUE(pixel) > PIXEL_RED(pixel));
    TASK_CHECK(PIXEL_BLUE(pixel) > PIXEL_GREEN(pixel));
    TASK_CHECK(PIXEL_RED(pixel) < 120);
    return 0;
}

/* Two shades of the same hue differ only in lightness/chroma: the arc is zero
   length, so neither option may sweep around the wheel (which float round-off
   in the OKLCH round trip could otherwise provoke). */
static int case_same_hue_zero_arc(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 0, 0, 1}}, {1.f, {0.5f, 0, 0, 1}}};
    uint32_t short_arc = render_linear(stops, ARRAY_LEN(stops), 1, 0, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 5.f, 5, 5, 1.f);
    uint32_t long_arc = render_linear(stops, ARRAY_LEN(stops), 1, 1, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 5.f, 5, 5, 1.f);
    for(int i = 0; i < 2; ++i) {
        uint32_t pixel = i == 0 ? short_arc : long_arc;
        TASK_CHECK(PIXEL_RED(pixel) > 150);
        TASK_CHECK(PIXEL_GREEN(pixel) < 30);
        TASK_CHECK(PIXEL_BLUE(pixel) < 30);
    }
    TASK_CHECK(PIXEL_RED(short_arc) == PIXEL_RED(long_arc));
    return 0;
}

/* The arc helper itself: equal hues sweep nothing, opposite hues pick the
   positive direction for the short arc and the negative one for the long arc. */
static int case_arc_angles(void)
{
    const float pi = PLUTOVG_PI;
    TASK_CHECK(plutovg_oklch_hue_arc(1.f, 1.f, 0) == 0.f);
    TASK_CHECK(plutovg_oklch_hue_arc(1.f, 1.f, 1) == 0.f);
    TASK_CHECK(plutovg_oklch_hue_arc(0.2f, 0.2f + 1e-7f, 1) == 0.f);
    TASK_CHECK(fabsf(plutovg_oklch_hue_arc(0.f, pi, 0) - pi) < 1e-4f);
    TASK_CHECK(fabsf(plutovg_oklch_hue_arc(0.f, pi, 1) + pi) < 1e-4f);
    TASK_CHECK(fabsf(plutovg_oklch_hue_arc(pi, 0.f, 0) - pi) < 1e-4f);
    TASK_CHECK(plutovg_oklch_hue_arc(0.1f, 0.3f, 0) > 0.f);
    TASK_CHECK(plutovg_oklch_hue_arc(0.1f, 0.3f, 1) < 0.f);
    return 0;
}

/* Fully transparent endpoints contribute no visible color; the premultiplied
   alpha fraction is all that the eye can see. */
static int case_alpha_premultiplied_midpoint(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 0, 0, 1}}, {1.f, {0, 0, 1, 0}}};
    uint32_t pixel = render_linear(stops, ARRAY_LEN(stops), 1, 0, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 9.f, 9, 9, 1.f);
    int alpha = PIXEL_ALPHA(pixel);
    TASK_CHECK(alpha >= 120 && alpha <= 135);
    TASK_CHECK(PIXEL_RED(pixel) == alpha);
    TASK_CHECK(PIXEL_GREEN(pixel) == 0);
    TASK_CHECK(PIXEL_BLUE(pixel) == 0);
    return 0;
}

/* Transparency at either end must not inject the hidden RGB hue into the
   visible gradient: red -> transparent blue stays red. */
static int case_transparent_endpoint_hue(void)
{
    const plutovg_gradient_stop_t to_transparent[] = {{0.f, {1, 0, 0, 1}}, {1.f, {0, 0, 1, 0}}};
    const plutovg_gradient_stop_t from_transparent[] = {{0.f, {0, 0, 1, 0}}, {1.f, {1, 0, 0, 1}}};
    for(int pass = 0; pass < 2; ++pass) {
        const plutovg_gradient_stop_t* stops = pass == 0 ? to_transparent : from_transparent;
        uint32_t pixel = render_linear(stops, 2, 1, 0, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 9.f, 9, 9, 1.f);
        TASK_CHECK(PIXEL_RED(pixel) > 100);
        TASK_CHECK(PIXEL_BLUE(pixel) == 0);
        TASK_CHECK(PIXEL_GREEN(pixel) == 0);
    }
    return 0;
}

/* Both endpoints transparent: nothing visible and no hue to divide by zero. */
static int case_all_transparent_endpoints(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 0, 0, 0}}, {1.f, {0, 0, 1, 0}}};
    uint32_t pixel = render_linear(stops, ARRAY_LEN(stops), 1, 0, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 9.f, 9, 9, 1.f);
    TASK_CHECK(PIXEL_ALPHA(pixel) == 0);
    return 0;
}

/* A duplicate offset takes the last color at that offset while the segments on
   either side each keep their own hue arc. */
static int case_duplicate_offset_hard_stop(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1, 0, 0, 1}}, {0.5f, {0, 0, 1, 1}},
        {0.5f, {0, 1, 0, 1}}, {1.f, {0, 1, 0, 1}}
    };
    for(int long_arc = 0; long_arc <= 1; ++long_arc) {
        raster_t raster;
        raster_init(&raster, 5, 1);
        plutovg_canvas_t* canvas = plutovg_canvas_create(raster.surface);
        plutovg_paint_t* paint = plutovg_paint_create_linear_gradient_oklch(0.5f, 0.f, 4.5f, 0.f, PLUTOVG_SPREAD_METHOD_PAD, stops, ARRAY_LEN(stops), NULL, long_arc);
        plutovg_canvas_set_paint(canvas, paint);
        plutovg_canvas_paint(canvas);

        /* The left segment resolves through its own short/long red->blue arc. */
        uint32_t left = raster_at(&raster, 1, 0);
        if(long_arc) {
            TASK_CHECK(PIXEL_GREEN(left) > 100);
            TASK_CHECK(PIXEL_BLUE(left) < 30);
        } else {
            TASK_CHECK(PIXEL_BLUE(left) > 150);
            TASK_CHECK(PIXEL_GREEN(left) < 30);
        }

        /* Exactly at the duplicate offset the final green stop wins, and the
           right segment stays flat green rather than smearing the turn. */
        for(int x = 2; x < 5; ++x) {
            uint32_t pixel = raster_at(&raster, x, 0);
            TASK_CHECK(PIXEL_GREEN(pixel) > 250);
            TASK_CHECK(PIXEL_RED(pixel) < 10);
            TASK_CHECK(PIXEL_BLUE(pixel) < 10);
        }

        plutovg_paint_destroy(paint);
        plutovg_canvas_destroy(canvas);
        raster_destroy(&raster);
    }
    return 0;
}

/* The original brush keeps its exact sRGB interpolation table. */
static int case_legacy_brush_unchanged(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 0, 0, 1}}, {1.f, {0, 0, 1, 1}}};
    uint32_t pixel = render_linear(stops, ARRAY_LEN(stops), 0, 0, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 5.f, 5, 5, 1.f);
    TASK_CHECK(PIXEL_ALPHA(pixel) == 255);
    TASK_CHECK(PIXEL_RED(pixel) >= 127 && PIXEL_RED(pixel) <= 129);
    TASK_CHECK(PIXEL_GREEN(pixel) == 0);
    TASK_CHECK(PIXEL_BLUE(pixel) >= 126 && PIXEL_BLUE(pixel) <= 128);
    return 0;
}

/* The legacy brush must survive repeated drawing with repeat and reflect
   spreads: each row is identical and the pattern wraps around. */
static int case_legacy_repeat_reflect(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 0, 0, 1}}, {1.f, {0, 0, 1, 1}}};
    const plutovg_spread_method_t spreads[] = {PLUTOVG_SPREAD_METHOD_REPEAT, PLUTOVG_SPREAD_METHOD_REFLECT};
    for(int s = 0; s < ARRAY_LEN(spreads); ++s) {
        raster_t raster;
        raster_init(&raster, 20, 3);
        plutovg_canvas_t* canvas = plutovg_canvas_create(raster.surface);
        plutovg_paint_t* paint = plutovg_paint_create_linear_gradient(0.f, 0.f, 20.f, 0.f, spreads[s], stops, ARRAY_LEN(stops), NULL);
        plutovg_canvas_set_paint(canvas, paint);
        for(int pass = 0; pass < 2; ++pass)
            plutovg_canvas_paint(canvas);

        for(int x = 0; x < 20; ++x) {
            uint32_t first = raster_at(&raster, x, 1);
            TASK_CHECK(first == raster_at(&raster, x, 0));
            TASK_CHECK(first == raster_at(&raster, x, 2));
            TASK_CHECK(PIXEL_ALPHA(first) == 255);
        }
        /* The left edge of a repeated/reflected ramp is red and the wrap point
           in the middle is blue-ish, so the table really covers [0,1). */
        TASK_CHECK(PIXEL_RED(raster_at(&raster, 0, 1)) > 230);
        TASK_CHECK(PIXEL_BLUE(raster_at(&raster, 19, 1)) > 230);
        int mid_red = PIXEL_RED(raster_at(&raster, 10, 1));
        int mid_blue = PIXEL_BLUE(raster_at(&raster, 10, 1));
        TASK_CHECK(mid_red > 110 && mid_red < 140);
        TASK_CHECK(mid_blue > 110 && mid_blue < 140);

        plutovg_paint_destroy(paint);
        plutovg_canvas_destroy(canvas);
        raster_destroy(&raster);
    }
    return 0;
}

/* Legacy and OKLCH brushes must alternate on one canvas without leaking any
   configuration into each other. */
static int case_brushes_alternate_on_canvas(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 0, 0, 1}}, {1.f, {0, 0, 1, 1}}};
    raster_t raster;
    raster_init(&raster, 5, 5);
    plutovg_canvas_t* canvas = plutovg_canvas_create(raster.surface);

    for(int pass = 0; pass < 3; ++pass) {
        plutovg_paint_t* legacy = plutovg_paint_create_linear_gradient(0.f, 0.f, 5.f, 0.f, PLUTOVG_SPREAD_METHOD_PAD, stops, ARRAY_LEN(stops), NULL);
        plutovg_canvas_set_paint(canvas, legacy);
        plutovg_canvas_paint(canvas);
        uint32_t legacy_pixel = raster_at(&raster, 2, 2);
        plutovg_paint_destroy(legacy);

        TASK_CHECK(PIXEL_RED(legacy_pixel) >= 127 && PIXEL_RED(legacy_pixel) <= 129);
        TASK_CHECK(PIXEL_BLUE(legacy_pixel) >= 126 && PIXEL_BLUE(legacy_pixel) <= 128);

        plutovg_paint_t* oklch = plutovg_paint_create_linear_gradient_oklch(0.f, 0.f, 5.f, 0.f, PLUTOVG_SPREAD_METHOD_PAD, stops, ARRAY_LEN(stops), NULL, 0);
        plutovg_canvas_set_paint(canvas, oklch);
        plutovg_canvas_paint(canvas);
        uint32_t oklch_pixel = raster_at(&raster, 2, 2);
        plutovg_paint_destroy(oklch);

        TASK_CHECK(PIXEL_RED(oklch_pixel) > 150 || PIXEL_BLUE(oklch_pixel) > 150);
        TASK_CHECK(oklch_pixel != legacy_pixel);
    }

    plutovg_canvas_destroy(canvas);
    raster_destroy(&raster);
    return 0;
}

/* OKLCH drawing still respects clip and canvas opacity. */
static int case_clip_and_opacity(void)
{
    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 0, 0, 1}}, {1.f, {0, 0, 1, 1}}};
    raster_t raster;
    raster_init(&raster, 8, 8);
    plutovg_canvas_t* canvas = plutovg_canvas_create(raster.surface);
    plutovg_paint_t* paint = plutovg_paint_create_linear_gradient_oklch(0.f, 0.f, 8.f, 0.f, PLUTOVG_SPREAD_METHOD_PAD, stops, ARRAY_LEN(stops), NULL, 0);
    plutovg_canvas_set_paint(canvas, paint);
    plutovg_canvas_set_opacity(canvas, 0.5f);
    plutovg_canvas_clip_rect(canvas, 2, 2, 4, 4);
    plutovg_canvas_paint(canvas);

    TASK_CHECK(PIXEL_ALPHA(raster_at(&raster, 0, 0)) == 0);
    int alpha = PIXEL_ALPHA(raster_at(&raster, 4, 4));
    TASK_CHECK(alpha >= 120 && alpha <= 135);
    /* Both premultiplied channels survive, so opacity scales the perceptual
       color rather than flattening it. */
    TASK_CHECK(PIXEL_RED(raster_at(&raster, 4, 4)) > 60);
    TASK_CHECK(PIXEL_BLUE(raster_at(&raster, 4, 4)) > 60);

    plutovg_paint_destroy(paint);
    plutovg_canvas_destroy(canvas);
    raster_destroy(&raster);
    return 0;
}

/* A single stop and a zero-radius radial gradient must not crash. */
static int case_degenerate_inputs(void)
{
    const plutovg_gradient_stop_t single[] = {{0.25f, {0, 1, 0, 1}}};
    uint32_t pixel = render_linear(single, 1, 1, 0, PLUTOVG_SPREAD_METHOD_PAD, 0.f, 9.f, 9, 9, 1.f);
    TASK_CHECK(PIXEL_GREEN(pixel) > 250);

    const plutovg_gradient_stop_t stops[] = {{0.f, {1, 0, 0, 1}}, {1.f, {0, 0, 1, 1}}};
    /* A zero-radius radial degenerates exactly like the legacy brush. */
    uint32_t radial = render_radial(stops, ARRAY_LEN(stops), 1, 1, 0.f);
    uint32_t legacy = render_radial(stops, ARRAY_LEN(stops), 0, 0, 0.f);
    TASK_CHECK(radial == legacy);
    return 0;
}

const struct task_case task_cases[] = {
    {"paletteArcs", "midpoint_keeps_chroma", case_arc_midpoint_keeps_chroma},
    {"paletteArcs", "arc_direction_changes_drawing", case_arc_direction_changes_drawing},
    {"paletteArcs", "radial_arc_direction", case_radial_arc_direction},
    {"paletteArcs", "borrows_hue_from_colored_endpoint", case_arc_borrows_hue_from_colored_endpoint},
    {"paletteArcs", "same_hue_zero_arc", case_same_hue_zero_arc},
    {"paletteArcs", "arc_angles", case_arc_angles},
    {"paletteArcs", "duplicate_offset_hard_stop", case_duplicate_offset_hard_stop},
    {"paletteAlpha", "alpha_premultiplied_midpoint", case_alpha_premultiplied_midpoint},
    {"paletteAlpha", "transparent_endpoint_hue", case_transparent_endpoint_hue},
    {"paletteAlpha", "all_transparent_endpoints", case_all_transparent_endpoints},
    {"paletteAlpha", "clip_and_opacity", case_clip_and_opacity},
    {"paletteCompatibility", "legacy_brush_unchanged", case_legacy_brush_unchanged},
    {"paletteCompatibility", "legacy_repeat_reflect", case_legacy_repeat_reflect},
    {"paletteCompatibility", "brushes_alternate_on_canvas", case_brushes_alternate_on_canvas},
    {"paletteCompatibility", "degenerate_inputs", case_degenerate_inputs}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
