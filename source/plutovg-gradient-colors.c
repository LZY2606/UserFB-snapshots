/*
 * OKLCH gradient color interpolation shared by the linear and radial gradient
 * brushes. Converts sRGB stops to OKLCH, interpolates along a directed hue arc
 * and alpha-premultiplied lightness/chroma, then converts back to sRGB.
 */

#include "plutovg-gradient-colors.h"
#include "plutovg-private.h"
#include "plutovg-utils.h"

#define PLUTOVG_OKLCH_EPSILON 1e-6f

static inline float srgb_to_linear(float value)
{
    if(value <= 0.04045f)
        return value / 12.92f;
    return powf((value + 0.055f) / 1.055f, 2.4f);
}

static inline float linear_to_srgb(float value)
{
    if(value <= 0.0031308f)
        return 12.92f * value;
    return 1.055f * powf(value, 1.f / 2.4f) - 0.055f;
}

void plutovg_color_to_oklch(const plutovg_color_t* color, plutovg_oklch_t* oklch)
{
    float r = srgb_to_linear(plutovg_clamp(color->r, 0.f, 1.f));
    float g = srgb_to_linear(plutovg_clamp(color->g, 0.f, 1.f));
    float b = srgb_to_linear(plutovg_clamp(color->b, 0.f, 1.f));

    float l = 0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b;
    float m = 0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b;
    float s = 0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b;

    l = cbrtf(l);
    m = cbrtf(m);
    s = cbrtf(s);

    float lab_l = 0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s;
    float lab_a = 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s;
    float lab_b = 0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s;

    oklch->l = lab_l;
    oklch->c = hypotf(lab_a, lab_b);
    oklch->h = atan2f(lab_b, lab_a);
    if(oklch->h < 0.f)
        oklch->h += PLUTOVG_TWO_PI;
    oklch->a = plutovg_clamp(color->a, 0.f, 1.f);
}

void plutovg_oklch_to_color(const plutovg_oklch_t* oklch, plutovg_color_t* color)
{
    float lab_a = oklch->c * cosf(oklch->h);
    float lab_b = oklch->c * sinf(oklch->h);

    /* inverse of M2 */
    float l = 0.9999999985f * oklch->l + 0.3963377922f * lab_a + 0.2158037581f * lab_b;
    float m = 1.0000000089f * oklch->l - 0.1055613423f * lab_a - 0.0638541748f * lab_b;
    float s = 1.0000000547f * oklch->l - 0.0894841821f * lab_a - 1.2914855379f * lab_b;

    l = l * l * l;
    m = m * m * m;
    s = s * s * s;

    /* inverse of M1 */
    float r = 4.0767416613f * l - 3.3077115904f * m + 0.2309699287f * s;
    float g = -1.2684380041f * l + 2.6097574007f * m - 0.3413193963f * s;
    float b = -0.0041960865f * l - 0.7034186145f * m + 1.7076147009f * s;

    r = plutovg_clamp(r, 0.f, 1.f);
    g = plutovg_clamp(g, 0.f, 1.f);
    b = plutovg_clamp(b, 0.f, 1.f);

    color->r = plutovg_clamp(linear_to_srgb(r), 0.f, 1.f);
    color->g = plutovg_clamp(linear_to_srgb(g), 0.f, 1.f);
    color->b = plutovg_clamp(linear_to_srgb(b), 0.f, 1.f);
    color->a = plutovg_clamp(oklch->a, 0.f, 1.f);
}

/* Returns true when the endpoint has a hue worth preserving: sufficient chroma
   and a visible alpha. Transparent endpoints exist only to fade a color out, so
   their RGB must not steer the hue of anything the eye can see. */
static inline bool oklch_has_hue(const plutovg_oklch_t* oklch)
{
    return oklch->c >= PLUTOVG_OKLCH_EPSILON && oklch->a != 0.f;
}

float plutovg_oklch_hue_arc(float from, float to, int long_arc)
{
    /* Shortest directed arc, normalized to (-pi, pi] so that exactly opposite
       hues resolve to a positive arc. Round-off from the color round trip must
       not turn an identical hue into a full sweep through the opposite arc. */
    float delta = to - from;
    while(delta > PLUTOVG_PI)
        delta -= PLUTOVG_TWO_PI;
    while(delta <= -PLUTOVG_PI)
        delta += PLUTOVG_TWO_PI;

    if(delta > -PLUTOVG_OKLCH_EPSILON && delta < PLUTOVG_OKLCH_EPSILON)
        return 0.f;
    if(long_arc)
        return delta > 0.f ? delta - PLUTOVG_TWO_PI : delta + PLUTOVG_TWO_PI;
    return delta;
}

void plutovg_gradient_interpolate_oklch(const plutovg_color_t* from, const plutovg_color_t* to, float t, int long_arc, plutovg_color_t* result)
{
    plutovg_oklch_t a, b, out;
    plutovg_color_to_oklch(from, &a);
    plutovg_color_to_oklch(to, &b);

    bool a_has_hue = oklch_has_hue(&a);
    bool b_has_hue = oklch_has_hue(&b);
    float h1 = a.h;
    float h2 = b.h;

    if(!a_has_hue && b_has_hue) {
        h1 = h2;
    } else if(!b_has_hue && a_has_hue) {
        h2 = h1;
    } else if(!a_has_hue && !b_has_hue) {
        h1 = h2 = 0.f;
    }

    float delta = plutovg_oklch_hue_arc(h1, h2, long_arc);

    float alpha = a.a * (1.f - t) + b.a * t;
    out.a = plutovg_clamp(alpha, 0.f, 1.f);
    out.h = h1 + delta * t;

    if(alpha > 0.f) {
        out.l = (a.l * a.a * (1.f - t) + b.l * b.a * t) / alpha;
        out.c = (a.c * a.a * (1.f - t) + b.c * b.a * t) / alpha;
    } else {
        out.l = 0.f;
        out.c = 0.f;
    }

    plutovg_oklch_to_color(&out, result);
}

static inline uint32_t premultiply_packed(const plutovg_color_t* color, float opacity)
{
    uint32_t alpha = (uint32_t)lroundf(plutovg_clamp(color->a * opacity, 0.f, 1.f) * 255.f);
    uint32_t r = (uint32_t)lroundf(plutovg_clamp(color->r, 0.f, 1.f) * alpha);
    uint32_t g = (uint32_t)lroundf(plutovg_clamp(color->g, 0.f, 1.f) * alpha);
    uint32_t b = (uint32_t)lroundf(plutovg_clamp(color->b, 0.f, 1.f) * alpha);
    return (alpha << 24) | (r << 16) | (g << 8) | b;
}

void plutovg_gradient_build_oklch_colortable(const plutovg_gradient_stop_t* stops, int nstops, float opacity, int long_arc, uint32_t* colortable, int size)
{
    if(nstops <= 0)
        return;

    if(nstops == 1) {
        for(int i = 0; i < size; ++i)
            colortable[i] = premultiply_packed(&stops[0].color, opacity);
        return;
    }

    /* Position of stop index `next`; advances monotonically with the sample
       position so duplicate offsets naturally resolve to the last stop. */
    int next = 0;
    for(int i = 0; i < size; ++i) {
        float pos = ((float)i + 0.5f) / (float)size;
        while(next + 1 < nstops && stops[next + 1].offset <= pos)
            ++next;

        const plutovg_gradient_stop_t* from = stops + next;
        if(next + 1 >= nstops) {
            colortable[i] = premultiply_packed(&from->color, opacity);
            continue;
        }

        const plutovg_gradient_stop_t* to = from + 1;
        if(to->offset <= from->offset) {
            colortable[i] = premultiply_packed(&to->color, opacity);
            continue;
        }

        float t = plutovg_clamp((pos - from->offset) / (to->offset - from->offset), 0.f, 1.f);
        plutovg_color_t color;
        plutovg_gradient_interpolate_oklch(&from->color, &to->color, t, long_arc, &color);
        colortable[i] = premultiply_packed(&color, opacity);
    }
}

plutovg_paint_t* plutovg_paint_create_linear_gradient_oklch(float x1, float y1, float x2, float y2, plutovg_spread_method_t spread, const plutovg_gradient_stop_t* stops, int nstops, const plutovg_matrix_t* matrix, int long_arc)
{
    plutovg_paint_t* paint = plutovg_paint_create_linear_gradient(x1, y1, x2, y2, spread, stops, nstops, matrix);
    plutovg_gradient_paint_t* gradient = (plutovg_gradient_paint_t*)paint;
    gradient->long_arc = long_arc != 0;
    gradient->build_colortable = plutovg_gradient_build_oklch_colortable;
    return paint;
}

plutovg_paint_t* plutovg_paint_create_radial_gradient_oklch(float cx, float cy, float cr, float fx, float fy, float fr, plutovg_spread_method_t spread, const plutovg_gradient_stop_t* stops, int nstops, const plutovg_matrix_t* matrix, int long_arc)
{
    plutovg_paint_t* paint = plutovg_paint_create_radial_gradient(cx, cy, cr, fx, fy, fr, spread, stops, nstops, matrix);
    plutovg_gradient_paint_t* gradient = (plutovg_gradient_paint_t*)paint;
    gradient->long_arc = long_arc != 0;
    gradient->build_colortable = plutovg_gradient_build_oklch_colortable;
    return paint;
}
