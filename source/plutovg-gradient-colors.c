#include "plutovg-gradient-colors.h"
#include "plutovg-utils.h"

/*
 * Shared gradient color tables.
 *
 * Both gradient color spaces build the same 1024-entry premultiplied color
 * table sampled by the linear and radial painters:
 *
 *   - sRGB: interpolate premultiplied sRGB stops (the original behavior).
 *   - OKLCH: convert each sRGB stop to OKLCH, interpolate lightness and chroma
 *     with alpha premultiplication along one directed hue arc per segment,
 *     then convert back and clamp to displayable sRGB.
 *
 * The OKLCH conversion follows task_support/oklab-reference.md, using Bjorn
 * Ottosson's D65 matrices.
 */

#define OKLCH_CHROMA_EPSILON 1e-6f
#define OKLCH_PI 3.14159265358979323846f
#define OKLCH_TWO_PI 6.28318530717958647692f

typedef struct {
    float l;
    float c;
    float h;
    float a;
    bool hue_valid;
} gradient_oklch_stop_t;

static inline uint32_t gradient_premultiply(const plutovg_color_t* color, float opacity)
{
    uint32_t alpha = lroundf(color->a * opacity * 255);
    uint32_t pr = lroundf(color->r * alpha);
    uint32_t pg = lroundf(color->g * alpha);
    uint32_t pb = lroundf(color->b * alpha);
    return (alpha << 24) | (pr << 16) | (pg << 8) | (pb);
}

static inline uint32_t gradient_interpolate_pixel_255(uint32_t x, uint32_t a, uint32_t y, uint32_t b)
{
    uint32_t t = (x & 0xff00ff) * a + (y & 0xff00ff) * b;
    t = (t + ((t >> 8) & 0xff00ff) + 0x800080) >> 8;
    t &= 0xff00ff;

    x = ((x >> 8) & 0xff00ff) * a + ((y >> 8) & 0xff00ff) * b;
    x = (x + ((x >> 8) & 0xff00ff) + 0x800080);
    x &= 0xff00ff00;
    x |= t;
    return x;
}

static inline float gradient_srgb_to_linear(float x)
{
    return x <= 0.04045f ? x / 12.92f : powf((x + 0.055f) / 1.055f, 2.4f);
}

static inline float gradient_linear_to_srgb(float x)
{
    return x <= 0.0031308f ? 12.92f * x : 1.055f * powf(x, 1.f / 2.4f) - 0.055f;
}

static inline float gradient_cbrt(float x)
{
    return x < 0.f ? -powf(-x, 1.f / 3.f) : powf(x, 1.f / 3.f);
}

static void gradient_color_to_oklab(const plutovg_color_t* color, float* out_l, float* out_a, float* out_b)
{
    float r = gradient_srgb_to_linear(color->r);
    float g = gradient_srgb_to_linear(color->g);
    float b = gradient_srgb_to_linear(color->b);

    float l = gradient_cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    float m = gradient_cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    float s = gradient_cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);

    *out_l = 0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s;
    *out_a = 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s;
    *out_b = 0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s;
}

static void gradient_oklab_to_color(float lab_l, float lab_a, float lab_b, float alpha, plutovg_color_t* color)
{
    float l_ = 0.999999998451f * lab_l + 0.396337792174f * lab_a + 0.215803758061f * lab_b;
    float m_ = 1.000000008882f * lab_l - 0.105561342324f * lab_a - 0.063854174772f * lab_b;
    float s_ = 1.000000054672f * lab_l - 0.089484182095f * lab_a - 1.291485537864f * lab_b;

    float l = l_ * l_ * l_;
    float m = m_ * m_ * m_;
    float s = s_ * s_ * s_;

    float r = 4.076741661348f * l - 3.307711590408f * m + 0.230969928729f * s;
    float g = -1.268438004092f * l + 2.609757400663f * m - 0.341319396310f * s;
    float b = -0.004196086542f * l - 0.703418614459f * m + 1.707614700931f * s;

    r = plutovg_clamp(r, 0.f, 1.f);
    g = plutovg_clamp(g, 0.f, 1.f);
    b = plutovg_clamp(b, 0.f, 1.f);

    color->r = gradient_linear_to_srgb(r);
    color->g = gradient_linear_to_srgb(g);
    color->b = gradient_linear_to_srgb(b);
    color->a = alpha;
}

static void gradient_color_to_oklch(const plutovg_color_t* color, gradient_oklch_stop_t* stop)
{
    float lab_l, lab_a, lab_b;
    gradient_color_to_oklab(color, &lab_l, &lab_a, &lab_b);
    stop->l = lab_l;
    stop->c = hypotf(lab_a, lab_b);
    stop->h = atan2f(lab_b, lab_a);
    stop->a = plutovg_clamp(color->a, 0.f, 1.f);
    stop->hue_valid = stop->c >= OKLCH_CHROMA_EPSILON && stop->a > 0.f;
}

/*
 * Directed hue delta from h0 to h1. Equal hues produce a zero-length arc.
 * Exactly opposite hues take the positive direction for a short arc and the
 * negative direction for a long arc.
 */
static float gradient_hue_delta(float h0, float h1, int long_arc)
{
    float delta = h1 - h0;
    delta = fmodf(delta, OKLCH_TWO_PI);
    if(delta <= -OKLCH_PI)
        delta += OKLCH_TWO_PI;
    else if(delta > OKLCH_PI)
        delta -= OKLCH_TWO_PI;

    if(delta == 0.f)
        return 0.f;

    if(fabsf(fabsf(delta) - OKLCH_PI) < 1e-5f)
        return long_arc ? -OKLCH_PI : OKLCH_PI;

    if(long_arc)
        return delta > 0.f ? delta - OKLCH_TWO_PI : delta + OKLCH_TWO_PI;
    return delta;
}

static uint32_t gradient_oklch_color(const gradient_oklch_stop_t* first, const gradient_oklch_stop_t* second, float t, float opacity, int long_arc)
{
    float alpha = first->a + (second->a - first->a) * t;
    float premul_l = first->l * first->a + (second->l * second->a - first->l * first->a) * t;
    float premul_c = first->c * first->a + (second->c * second->a - first->c * first->a) * t;

    float l = 0.f, c = 0.f;
    if(alpha > 0.f) {
        l = premul_l / alpha;
        c = premul_c / alpha;
    }

    float h0 = first->h;
    float h1 = second->h;
    if(!first->hue_valid) {
        if(second->hue_valid) {
            h0 = h1;
        } else {
            h0 = 0.f;
            h1 = 0.f;
        }
    } else if(!second->hue_valid) {
        h1 = h0;
    }

    float h = h0 + gradient_hue_delta(h0, h1, long_arc) * t;
    float lab_a = c * cosf(h);
    float lab_b = c * sinf(h);

    plutovg_color_t color;
    gradient_oklab_to_color(l, lab_a, lab_b, alpha, &color);
    return gradient_premultiply(&color, opacity);
}

static void gradient_build_srgb_colortable(uint32_t* colortable, int size, const plutovg_gradient_stop_t* stops, int nstops, float opacity)
{
    int i, pos = 0;
    const plutovg_gradient_stop_t *curr, *next, *start, *last;
    uint32_t curr_color, next_color, last_color;
    uint32_t dist, idist;
    float delta, t, incr, fpos;

    start = stops;
    curr = start;
    curr_color = gradient_premultiply(&curr->color, opacity);

    colortable[pos++] = curr_color;
    incr = 1.0f / size;
    fpos = 1.5f * incr;

    while(fpos <= curr->offset && pos < size) {
        colortable[pos] = colortable[pos - 1];
        ++pos;
        fpos += incr;
    }

    for(i = 0; i < nstops - 1; i++) {
        curr = (start + i);
        next = (start + i + 1);
        if(curr->offset == next->offset)
            continue;
        delta = 1.f / (next->offset - curr->offset);
        next_color = gradient_premultiply(&next->color, opacity);
        while(fpos < next->offset && pos < size) {
            t = (fpos - curr->offset) * delta;
            dist = (uint32_t)(255 * t);
            idist = 255 - dist;
            colortable[pos] = gradient_interpolate_pixel_255(curr_color, idist, next_color, dist);
            ++pos;
            fpos += incr;
        }

        curr_color = next_color;
    }

    last = start + nstops - 1;
    last_color = gradient_premultiply(&last->color, opacity);
    for(; pos < size; ++pos)
        colortable[pos] = last_color;
}

static void gradient_build_oklch_colortable(uint32_t* colortable, int size, const plutovg_gradient_stop_t* stops, int nstops, float opacity, int long_arc)
{
    gradient_oklch_stop_t* converted = malloc(nstops * sizeof(gradient_oklch_stop_t));
    if(converted == NULL) {
        for(int pos = 0; pos < size; ++pos)
            colortable[pos] = 0;
        return;
    }

    for(int i = 0; i < nstops; ++i)
        gradient_color_to_oklch(&stops[i].color, &converted[i]);

    float incr = 1.f / size;
    for(int pos = 0; pos < size; ++pos) {
        /* Sample at the center of the table cell, matching the sRGB path. */
        float fpos = (pos + 0.5f) * incr;

        /* The last stop at or before fpos owns that position, so duplicate
         * offsets resolve to the last color while the segments on either side
         * keep their own hue arcs. */
        int index = 0;
        while(index + 1 < nstops && stops[index + 1].offset <= fpos)
            ++index;

        if(index == nstops - 1 || fpos <= stops[index].offset) {
            const gradient_oklch_stop_t* stop = &converted[index];
            colortable[pos] = gradient_oklch_color(stop, stop, 0.f, opacity, long_arc);
        } else {
            const plutovg_gradient_stop_t* left = &stops[index];
            const plutovg_gradient_stop_t* right = &stops[index + 1];
            float span = right->offset - left->offset;
            float t = span > 0.f ? (fpos - left->offset) / span : 0.f;
            colortable[pos] = gradient_oklch_color(&converted[index], &converted[index + 1], t, opacity, long_arc);
        }
    }

    free(converted);
}

void plutovg_gradient_build_colortable(uint32_t* colortable, int size, const plutovg_gradient_stop_t* stops, int nstops, float opacity, bool oklch, int long_arc)
{
    if(colortable == NULL || size <= 0 || stops == NULL || nstops <= 0)
        return;

    if(oklch)
        gradient_build_oklch_colortable(colortable, size, stops, nstops, opacity, long_arc);
    else
        gradient_build_srgb_colortable(colortable, size, stops, nstops, opacity);
}
