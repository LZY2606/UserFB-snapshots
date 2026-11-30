#include "check.h"
#include "plutovg.h"

#include <stdint.h>
#include <stdio.h>

/*
 * Regression coverage for the OKLCH gradient paints.
 *
 * The paletteArcs group checks that short and long hue arcs are distinct when
 * the same coordinates are drawn twice, including the exactly-opposite tie.
 * paletteAlpha checks transparent endpoints and hue borrowing.
 * paletteCompatibility checks duplicate offsets, unchanged legacy output, and
 * alternating legacy/OKLCH use on one canvas.
 */

typedef struct {
    plutovg_surface_t* surface;
    plutovg_canvas_t* canvas;
} fixture_t;

static int fixture_init(fixture_t* f, int width, int height)
{
    f->surface = plutovg_surface_create(width, height);
    f->canvas = plutovg_canvas_create(f->surface);
    return f->surface != NULL && f->canvas != NULL;
}

static void fixture_done(fixture_t* f)
{
    plutovg_canvas_destroy(f->canvas);
    plutovg_surface_destroy(f->surface);
}

static uint32_t pixel_at(const plutovg_surface_t* surface, int x, int y)
{
    const uint32_t* row = (const uint32_t*)(plutovg_surface_get_data(surface) + y * plutovg_surface_get_stride(surface));
    return row[x];
}

static int red(uint32_t c) { return (int)((c >> 16) & 255); }
static int green(uint32_t c) { return (int)((c >> 8) & 255); }
static int blue(uint32_t c) { return (int)(c & 255); }
static int alpha(uint32_t c) { return (int)(c >> 24); }

static int near(int value, int expected, int tolerance)
{
    return value >= expected - tolerance && value <= expected + tolerance;
}

/* True when two 32-bit premultiplied colors differ in at least one channel by
 * more than the given tolerance. */
static int color_differs(uint32_t a, uint32_t b, int tolerance)
{
    return !near(red(a), red(b), tolerance)
        || !near(green(a), green(b), tolerance)
        || !near(blue(a), blue(b), tolerance)
        || !near(alpha(a), alpha(b), tolerance);
}

static uint32_t sample_linear_oklch(const plutovg_gradient_stop_t* stops, int nstops, int width, int long_arc, int x)
{
    fixture_t f;
    uint32_t value = 0;
    if(!fixture_init(&f, width, 1))
        return 0;
    plutovg_paint_t* paint = plutovg_paint_create_linear_gradient_oklch(0, 0, (float)width, 0, PLUTOVG_SPREAD_METHOD_PAD, stops, nstops, NULL, long_arc);
    if(paint) {
        plutovg_canvas_set_paint(f.canvas, paint);
        plutovg_canvas_paint(f.canvas);
        value = pixel_at(f.surface, x, 0);
        plutovg_paint_destroy(paint);
    }
    fixture_done(&f);
    return value;
}

/* ------------------------------------------------------------------ */
/* paletteArcs                                                         */
/* ------------------------------------------------------------------ */

/* Red to blue: short and long arcs pass through different hues. */
static int arcs_linear_short_long(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1.f, 0.f, 0.f, 1.f}},
        {1.f, {0.f, 0.f, 1.f, 1.f}}
    };
    uint32_t short_mid = sample_linear_oklch(stops, 2, 256, 0, 128);
    uint32_t long_mid = sample_linear_oklch(stops, 2, 256, 1, 128);

    /* Short arc stays in magenta; long arc sweeps through green. */
    TASK_CHECK(near(red(short_mid), 186, 8));
    TASK_CHECK(near(green(short_mid), 0, 8));
    TASK_CHECK(near(blue(short_mid), 194, 8));
    TASK_CHECK(near(red(long_mid), 0, 8));
    TASK_CHECK(near(green(long_mid), 147, 8));
    TASK_CHECK(near(blue(long_mid), 0, 8));
    TASK_CHECK(color_differs(short_mid, long_mid, 24));
    TASK_CHECK(alpha(short_mid) == 255 && alpha(long_mid) == 255);
    return 0;
}

/* The radial painter honors the same short/long choice at matching coordinates. */
static int arcs_radial_short_long(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1.f, 0.f, 0.f, 1.f}},
        {1.f, {0.f, 0.f, 1.f, 1.f}}
    };
    uint32_t mid[2];
    for(int arc = 0; arc < 2; ++arc) {
        fixture_t f;
        TASK_CHECK(fixture_init(&f, 128, 128));
        plutovg_paint_t* paint = plutovg_paint_create_radial_gradient_oklch(64.f, 64.f, 60.f, 64.f, 64.f, 0.f, PLUTOVG_SPREAD_METHOD_PAD, stops, 2, NULL, arc);
        TASK_CHECK(paint != NULL);
        plutovg_canvas_set_paint(f.canvas, paint);
        plutovg_canvas_paint(f.canvas);
        mid[arc] = pixel_at(f.surface, 94, 64);
        plutovg_paint_destroy(paint);
        fixture_done(&f);
    }

    TASK_CHECK(near(red(mid[0]), 184, 8) && near(blue(mid[0]), 196, 8) && green(mid[0]) <= 8);
    TASK_CHECK(near(green(mid[1]), 147, 8) && red(mid[1]) <= 8 && blue(mid[1]) <= 8);
    TASK_CHECK(color_differs(mid[0], mid[1], 24));
    return 0;
}

/* Exactly opposite hues: the short arc takes the positive direction, the long
 * arc the negative direction, so the two midpoints are mirror images. */
static int arcs_exactly_opposite(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {0.658457f, 0.42274f, 0.494657f, 1.f}},
        {1.f, {0.259727f, 0.564479f, 0.509553f, 1.f}}
    };
    uint32_t short_mid = sample_linear_oklch(stops, 2, 256, 0, 128);
    uint32_t long_mid = sample_linear_oklch(stops, 2, 256, 1, 128);

    TASK_CHECK(near(red(short_mid), 147, 8));
    TASK_CHECK(near(green(short_mid), 126, 8));
    TASK_CHECK(near(blue(short_mid), 69, 8));
    TASK_CHECK(near(red(long_mid), 109, 8));
    TASK_CHECK(near(green(long_mid), 126, 8));
    TASK_CHECK(near(blue(long_mid), 177, 8));
    TASK_CHECK(color_differs(short_mid, long_mid, 24));
    return 0;
}

/* Equal hues produce a zero-length arc: the midpoint keeps that hue and only
 * lightness/chroma move. */
static int arcs_zero_length(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1.f, 0.f, 0.f, 1.f}},
        {1.f, {0.6f, 0.1f, 0.1f, 1.f}}
    };
    uint32_t mid = sample_linear_oklch(stops, 2, 256, 0, 128);
    /* Both stops are red-dominant with no blue, so a zero-length arc keeps the
     * midpoint red-dominant rather than swinging to another hue. */
    TASK_CHECK(red(mid) > 150);
    TASK_CHECK(green(mid) < 60);
    TASK_CHECK(blue(mid) < 60);
    TASK_CHECK(alpha(mid) == 255);
    return 0;
}

/* ------------------------------------------------------------------ */
/* paletteAlpha                                                        */
/* ------------------------------------------------------------------ */

/* A fully transparent black endpoint must not drag the visible hue toward
 * black; hue comes from the opaque red endpoint and RGB is premultiplied. */
static int alpha_transparent_black_endpoint(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {0.f, 0.f, 0.f, 0.f}},
        {1.f, {1.f, 0.f, 0.f, 1.f}}
    };
    uint32_t mid = sample_linear_oklch(stops, 2, 256, 0, 128);
    int a = alpha(mid);
    TASK_CHECK(a >= 124 && a <= 132);
    TASK_CHECK(near(red(mid), a, 3));
    TASK_CHECK(green(mid) <= 2);
    TASK_CHECK(blue(mid) <= 2);
    return 0;
}

/* A transparent red endpoint borrows the opaque blue hue, so the visible
 * color fades toward blue rather than through magenta. */
static int alpha_transparent_red_endpoint(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1.f, 0.f, 0.f, 0.f}},
        {1.f, {0.f, 0.f, 1.f, 1.f}}
    };
    uint32_t mid = sample_linear_oklch(stops, 2, 256, 0, 128);
    int a = alpha(mid);
    TASK_CHECK(a >= 124 && a <= 132);
    TASK_CHECK(near(blue(mid), a, 3));
    TASK_CHECK(red(mid) <= 2);
    TASK_CHECK(green(mid) <= 2);
    return 0;
}

/* When both endpoints are transparent the hue is undefined, the result stays
 * fully transparent, and no NaN/premultiply artifact leaks through. */
static int alpha_both_transparent(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1.f, 0.f, 0.f, 0.f}},
        {1.f, {0.f, 1.f, 0.f, 0.f}}
    };
    uint32_t left = sample_linear_oklch(stops, 2, 256, 0, 16);
    uint32_t mid = sample_linear_oklch(stops, 2, 256, 0, 128);
    uint32_t right = sample_linear_oklch(stops, 2, 256, 0, 240);
    TASK_CHECK(alpha(left) == 0 && alpha(mid) == 0 && alpha(right) == 0);
    TASK_CHECK(left == 0 && mid == 0 && right == 0);
    return 0;
}

/* A near-gray stop has chroma below the epsilon, so it borrows the other
 * endpoint's hue instead of injecting a spurious one. */
static int alpha_low_chroma_borrows_hue(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {0.5f, 0.5f, 0.5f, 1.f}},
        {1.f, {0.f, 0.f, 1.f, 1.f}}
    };
    uint32_t mid = sample_linear_oklch(stops, 2, 256, 0, 128);
    /* The borrowed blue hue makes green and blue track together and keeps red
     * below both; a spurious gray hue would leave red near green. */
    TASK_CHECK(blue(mid) > green(mid));
    TASK_CHECK(green(mid) > red(mid) + 20);
    TASK_CHECK(blue(mid) > red(mid) + 60);
    TASK_CHECK(alpha(mid) == 255);
    return 0;
}

/* ------------------------------------------------------------------ */
/* paletteCompatibility                                                */
/* ------------------------------------------------------------------ */

static int compat_legacy_unchanged(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1.f, 0.f, 0.f, 1.f}},
        {1.f, {0.f, 0.f, 1.f, 1.f}}
    };
    fixture_t f;
    TASK_CHECK(fixture_init(&f, 256, 1));
    plutovg_paint_t* paint = plutovg_paint_create_linear_gradient(0, 0, 256, 0, PLUTOVG_SPREAD_METHOD_PAD, stops, 2, NULL);
    TASK_CHECK(paint != NULL);
    plutovg_canvas_set_paint(f.canvas, paint);
    plutovg_canvas_paint(f.canvas);
    uint32_t mid = pixel_at(f.surface, 128, 0);
    plutovg_paint_destroy(paint);
    fixture_done(&f);

    /* The original sRGB table interpolates straight to (128, 0, 127). */
    TASK_CHECK(near(red(mid), 128, 3));
    TASK_CHECK(green(mid) <= 2);
    TASK_CHECK(near(blue(mid), 127, 3));
    TASK_CHECK(alpha(mid) == 255);
    return 0;
}

/* A duplicate offset resolves to the last color at that offset, while the
 * segments on either side keep their own hue arcs and stay sharp. */
static int compat_duplicate_offset(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {0.f, 0.f, 1.f, 1.f}},
        {0.5f, {1.f, 0.f, 0.f, 1.f}},
        {0.5f, {0.f, 1.f, 0.f, 1.f}},
        {1.f, {0.f, 0.f, 1.f, 1.f}}
    };
    fixture_t f;
    TASK_CHECK(fixture_init(&f, 512, 1));
    plutovg_paint_t* paint = plutovg_paint_create_linear_gradient_oklch(0, 0, 512, 0, PLUTOVG_SPREAD_METHOD_PAD, stops, 4, NULL, 0);
    TASK_CHECK(paint != NULL);
    plutovg_canvas_set_paint(f.canvas, paint);
    plutovg_canvas_paint(f.canvas);

    uint32_t before = pixel_at(f.surface, 255, 0);
    uint32_t at = pixel_at(f.surface, 256, 0);
    uint32_t after = pixel_at(f.surface, 257, 0);

    /* Left segment lands on red, the duplicate offset resolves to green, and
     * the right segment begins from green. */
    TASK_CHECK(red(before) > 250 && green(before) <= 6 && blue(before) <= 12);
    TASK_CHECK(green(at) > 250 && red(at) <= 6 && blue(at) <= 12);
    TASK_CHECK(green(after) > 250 && red(after) <= 12);
    TASK_CHECK(after != before);

    plutovg_paint_destroy(paint);
    fixture_done(&f);
    return 0;
}

/* Legacy and OKLCH paints alternate on the same canvas and keep their own
 * results, with coverage/clip/opacity still following the gradient route. */
static int compat_alternating_paints(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1.f, 0.f, 0.f, 1.f}},
        {1.f, {0.f, 0.f, 1.f, 1.f}}
    };
    fixture_t f;
    TASK_CHECK(fixture_init(&f, 128, 8));

    /* Row 0: legacy paint, clipped to the middle. */
    plutovg_paint_t* legacy = plutovg_paint_create_linear_gradient(0, 0, 128, 0, PLUTOVG_SPREAD_METHOD_PAD, stops, 2, NULL);
    TASK_CHECK(legacy != NULL);
    plutovg_canvas_set_paint(f.canvas, legacy);
    plutovg_canvas_save(f.canvas);
    plutovg_canvas_clip_rect(f.canvas, 32, 0, 64, 1);
    plutovg_canvas_paint(f.canvas);
    plutovg_canvas_restore(f.canvas);
    plutovg_paint_destroy(legacy);

    /* Row 4: OKLCH long arc, same coordinates. */
    plutovg_paint_t* perceptual = plutovg_paint_create_linear_gradient_oklch(0, 0, 128, 0, PLUTOVG_SPREAD_METHOD_PAD, stops, 2, NULL, 1);
    TASK_CHECK(perceptual != NULL);
    plutovg_canvas_set_opacity(f.canvas, 1.f);
    plutovg_canvas_set_paint(f.canvas, perceptual);
    plutovg_canvas_save(f.canvas);
    plutovg_canvas_clip_rect(f.canvas, 32, 4, 64, 1);
    plutovg_canvas_paint(f.canvas);
    plutovg_canvas_restore(f.canvas);
    plutovg_paint_destroy(perceptual);

    /* Row 7: legacy again to prove the canvas remains usable by both. */
    legacy = plutovg_paint_create_linear_gradient(0, 0, 128, 0, PLUTOVG_SPREAD_METHOD_PAD, stops, 2, NULL);
    TASK_CHECK(legacy != NULL);
    plutovg_canvas_set_paint(f.canvas, legacy);
    plutovg_canvas_save(f.canvas);
    plutovg_canvas_clip_rect(f.canvas, 32, 7, 64, 1);
    plutovg_canvas_paint(f.canvas);
    plutovg_canvas_restore(f.canvas);
    plutovg_paint_destroy(legacy);

    TASK_CHECK(alpha(pixel_at(f.surface, 0, 0)) == 0);
    TASK_CHECK(alpha(pixel_at(f.surface, 64, 0)) == 255);
    TASK_CHECK(alpha(pixel_at(f.surface, 64, 4)) == 255);
    TASK_CHECK(alpha(pixel_at(f.surface, 64, 7)) == 255);
    TASK_CHECK(alpha(pixel_at(f.surface, 0, 4)) == 0);
    TASK_CHECK(alpha(pixel_at(f.surface, 0, 7)) == 0);

    /* Same coordinates, different arcs: the legacy row 0 and perceptual row 4
     * midpoints must differ. */
    TASK_CHECK(color_differs(pixel_at(f.surface, 64, 0), pixel_at(f.surface, 64, 4), 24));
    /* The two legacy rows agree. */
    TASK_CHECK(pixel_at(f.surface, 64, 0) == pixel_at(f.surface, 64, 7));

    fixture_done(&f);
    return 0;
}

/* The original paint redraws normally: repeating the same draw is idempotent
 * over an opaque result, and repeat/reflect spreads pad correctly. */
static int compat_repeat_draws(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1.f, 0.f, 0.f, 1.f}},
        {1.f, {0.f, 0.f, 1.f, 1.f}}
    };
    fixture_t f;
    TASK_CHECK(fixture_init(&f, 128, 4));
    plutovg_paint_t* legacy = plutovg_paint_create_linear_gradient(0, 0, 64, 0, PLUTOVG_SPREAD_METHOD_REPEAT, stops, 2, NULL);
    TASK_CHECK(legacy != NULL);
    plutovg_canvas_set_paint(f.canvas, legacy);
    plutovg_canvas_paint(f.canvas);
    uint32_t first_inside = pixel_at(f.surface, 10, 0);
    uint32_t first_wrapped = pixel_at(f.surface, 74, 0);
    plutovg_canvas_paint(f.canvas);
    uint32_t second_inside = pixel_at(f.surface, 10, 0);
    uint32_t second_wrapped = pixel_at(f.surface, 74, 0);

    /* Repeating spread wraps the pattern, so an equivalent phase matches. */
    TASK_CHECK(near(red(first_wrapped), red(first_inside), 4));
    TASK_CHECK(near(blue(first_wrapped), blue(first_inside), 4));
    TASK_CHECK(first_inside == second_inside);
    TASK_CHECK(first_wrapped == second_wrapped);
    TASK_CHECK(alpha(first_inside) == 255);

    plutovg_paint_destroy(legacy);
    fixture_done(&f);
    return 0;
}

/* Reflect and pad spreads still behave for the perceptual paint. */
static int compat_spread_modes(void)
{
    const plutovg_gradient_stop_t stops[] = {
        {0.f, {1.f, 0.f, 0.f, 1.f}},
        {1.f, {0.f, 0.f, 1.f, 1.f}}
    };
    uint32_t pad_end = 0, reflect_end = 0, repeat_end = 0;
    plutovg_spread_method_t modes[] = {PLUTOVG_SPREAD_METHOD_PAD, PLUTOVG_SPREAD_METHOD_REFLECT, PLUTOVG_SPREAD_METHOD_REPEAT};
    uint32_t* slots[] = {&pad_end, &reflect_end, &repeat_end};

    for(int i = 0; i < 3; ++i) {
        fixture_t f;
        TASK_CHECK(fixture_init(&f, 128, 1));
        plutovg_paint_t* paint = plutovg_paint_create_linear_gradient_oklch(0, 0, 64, 0, modes[i], stops, 2, NULL, 0);
        TASK_CHECK(paint != NULL);
        plutovg_canvas_set_paint(f.canvas, paint);
        plutovg_canvas_paint(f.canvas);
        *slots[i] = pixel_at(f.surface, 120, 0);
        plutovg_paint_destroy(paint);
        fixture_done(&f);
    }

    /* Pad clamps to the final blue; reflect and repeat wrap back toward red. */
    TASK_CHECK(blue(pad_end) > 240 && red(pad_end) <= 8);
    TASK_CHECK(reflect_end != pad_end);
    TASK_CHECK(repeat_end != pad_end);
    TASK_CHECK(red(reflect_end) > 40);
    TASK_CHECK(red(repeat_end) > 40);
    return 0;
}

const struct task_case task_cases[] = {
    {"paletteArcs", "linear_short_long", arcs_linear_short_long},
    {"paletteArcs", "radial_short_long", arcs_radial_short_long},
    {"paletteArcs", "exactly_opposite", arcs_exactly_opposite},
    {"paletteArcs", "zero_length", arcs_zero_length},
    {"paletteAlpha", "transparent_black_endpoint", alpha_transparent_black_endpoint},
    {"paletteAlpha", "transparent_red_endpoint", alpha_transparent_red_endpoint},
    {"paletteAlpha", "both_transparent", alpha_both_transparent},
    {"paletteAlpha", "low_chroma_borrows_hue", alpha_low_chroma_borrows_hue},
    {"paletteCompatibility", "legacy_unchanged", compat_legacy_unchanged},
    {"paletteCompatibility", "duplicate_offset", compat_duplicate_offset},
    {"paletteCompatibility", "alternating_paints", compat_alternating_paints},
    {"paletteCompatibility", "repeat_draws", compat_repeat_draws},
    {"paletteCompatibility", "spread_modes", compat_spread_modes}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
