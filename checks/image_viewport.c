/*
 * image_viewport.c - regression checks for explicit SVG <image> support in
 * the parser and the CPU rasterizer.
 *
 * Three groups are registered through task_cases / task_case_count:
 *   normal        - ordinary drawing, meet padding, document order
 *   boundary      - rotated slice clipping, invalidity, missing image, edges
 *   compatibility - legacy parse/rasterize, href precedence, reuse, re-fetch
 *
 * Only the public nsvg_image.h interface is used from production code.
 */

#include "../task_review/check.h"
#include "src/nsvg_image.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Two-colour memory image with transparent red corners                      */
/* ------------------------------------------------------------------------- */

#define IMG_W 4
#define IMG_H 4

static unsigned char g_source[IMG_W * IMG_H * 4];

static void NsvgImage(unsigned char* p)
{
    int x, y;
    for (y = 0; y < IMG_H; y++) {
        for (x = 0; x < IMG_W; x++) {
            unsigned char* px = p + ((size_t)y * IMG_W + (size_t)x) * 4;
            if (x < 2) {
                px[0] = 0; px[1] = 200; px[2] = 0; px[3] = 255;
            } else {
                px[0] = 0; px[1] = 0; px[2] = 200; px[3] = 255;
            }
            if ((x == 0 || x == IMG_W - 1) && (y == 0 || y == IMG_H - 1)) {
                /* Hidden red colour inside fully transparent pixels. */
                px[0] = 255; px[1] = 0; px[2] = 0; px[3] = 0;
            }
        }
    }
}

static const unsigned char* source_pixel(int x, int y)
{
    return &g_source[((size_t)y * IMG_W + (size_t)x) * 4];
}

/* ------------------------------------------------------------------------- */
/* Caller provided lookup / release callbacks                                */
/* ------------------------------------------------------------------------- */

typedef struct Fixture
{
    unsigned char* pixels;
    int width;
    int height;
    int stride;
    int fetchCount;
    int releaseCount;
    const char* failHref;
    char lastHref[128];
    int fetchDuringParse;
    int parsing;
} Fixture;

static void fixture_init(Fixture* f)
{
    memset(f, 0, sizeof(*f));
    f->pixels = g_source;
    f->width = IMG_W;
    f->height = IMG_H;
    f->stride = IMG_W * 4;
}

static int fixture_fetch(void* user, const char* href, NSVGImageBitmap* bitmap)
{
    Fixture* f = (Fixture*)user;
    f->fetchCount++;
    if (f->parsing)
        f->fetchDuringParse = 1;
    if (href != NULL) {
        strncpy(f->lastHref, href, sizeof(f->lastHref) - 1);
        f->lastHref[sizeof(f->lastHref) - 1] = '\0';
    }
    if (f->failHref != NULL && href != NULL && strcmp(href, f->failHref) == 0)
        return 0;
    bitmap->width = f->width;
    bitmap->height = f->height;
    bitmap->stride = f->stride;
    bitmap->pixels = f->pixels;
    return 1;
}

static void fixture_release(void* user, const char* href)
{
    Fixture* f = (Fixture*)user;
    (void)href;
    f->releaseCount++;
}

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static int parse_and_draw(const char* svg, Fixture* f, unsigned char* dst,
                          int w, int h, int stride, float tx, float ty, float scale)
{
    char copy[2048];
    NSVGimage* image;
    NSVGrasterizer* rasterizer;
    int ok;

    if (strlen(svg) >= sizeof(copy))
        return 0;
    strcpy(copy, svg);
    f->parsing = 1;
    image = nsvgParseWithImages(copy, "px", 96.0f);
    f->parsing = 0;
    if (image == NULL)
        return 0;

    rasterizer = nsvgCreateRasterizer();
    if (rasterizer == NULL) {
        nsvgDelete(image);
        return 0;
    }
    ok = nsvgRasterizeWithImages(rasterizer, image, tx, ty, scale, dst, w, h, stride,
                                 fixture_fetch, fixture_release, f);
    nsvgDeleteRasterizer(rasterizer);
    nsvgDelete(image);
    return ok;
}

static const unsigned char* at(const unsigned char* dst, int x, int y, int stride)
{
    return dst + (size_t)y * (size_t)stride + (size_t)x * 4;
}

static int same_rgba(const unsigned char* p, int r, int g, int b, int a)
{
    return p[0] == r && p[1] == g && p[2] == b && p[3] == a;
}

static void fill_sentinel(unsigned char* dst, int w, int h, int stride, unsigned char v)
{
    int y;
    for (y = 0; y < h; y++)
        memset(dst + (size_t)y * (size_t)stride, v, (size_t)w * 4);
}

static int buffer_matches(const unsigned char* a, const unsigned char* b, int w, int h, int stride)
{
    int y;
    for (y = 0; y < h; y++) {
        if (memcmp(a + (size_t)y * (size_t)stride, b + (size_t)y * (size_t)stride, (size_t)w * 4))
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* normal                                                                    */
/* ------------------------------------------------------------------------- */

/* Natural 4x4 image into a 4x4 viewport draws one source pixel per target
 * pixel, so the output must match the source exactly. */
static int normal_identity(void)
{
    Fixture f;
    unsigned char dst[4 * 4 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
        "<image href='mem:two' x='0' y='0' width='4' height='4'/>"
        "</svg>";
    int x, y;

    NsvgImage(g_source);
    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 4, 4, 16, 0, 0, 1));
    TASK_CHECK(f.fetchCount == 1);
    TASK_CHECK(f.releaseCount == 1);

    for (y = 0; y < 4; y++) {
        for (x = 0; x < 4; x++) {
            const unsigned char* p = at(dst, x, y, 16);
            const unsigned char* s = source_pixel(x, y);
            TASK_CHECK(p[3] == s[3]);
            if (s[3] == 255)
                TASK_CHECK(p[0] == s[0] && p[1] == s[1] && p[2] == s[2]);
        }
    }
    return 0;
}

/* tx/ty/scale are applied after the SVG user coordinate system. */
static int normal_offset_scale(void)
{
    Fixture f;
    unsigned char dst[8 * 8 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
        "<image href='mem:two' x='0' y='0' width='4' height='4'/>"
        "</svg>";
    int x, y;

    NsvgImage(g_source);
    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 8, 8, 32, 2, 2, 1));

    for (y = 0; y < 4; y++) {
        for (x = 0; x < 4; x++) {
            const unsigned char* p = at(dst, x + 2, y + 2, 32);
            const unsigned char* s = source_pixel(x, y);
            TASK_CHECK(p[3] == s[3]);
            if (s[3] == 255)
                TASK_CHECK(p[0] == s[0] && p[1] == s[1] && p[2] == s[2]);
        }
    }
    /* Outside the offset placement nothing was painted. */
    TASK_CHECK(at(dst, 0, 0, 32)[3] == 0);
    TASK_CHECK(at(dst, 7, 7, 32)[3] == 0);
    return 0;
}

/* Default xMidYMid meet letterboxes a 4x4 source inside an 8x4 viewport. */
static int normal_meet_padding(void)
{
    Fixture f;
    unsigned char dst[8 * 8 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
        "<image href='mem:two' x='0' y='0' width='8' height='4'/>"
        "</svg>";
    int x, y;

    NsvgImage(g_source);
    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 8, 8, 32, 0, 0, 1));

    /* The fitted 4x4 image is centred at x=2..6, y=0..4. */
    for (y = 0; y < 4; y++) {
        for (x = 0; x < 2; x++)
            TASK_CHECK(at(dst, x, y, 32)[3] == 0);       /* left padding */
        for (x = 6; x < 8; x++)
            TASK_CHECK(at(dst, x, y, 32)[3] == 0);       /* right padding */
        for (x = 0; x < 4; x++) {
            const unsigned char* p = at(dst, x + 2, y, 32);
            const unsigned char* s = source_pixel(x, y);
            TASK_CHECK(p[3] == s[3]);
            if (s[3] == 255)
                TASK_CHECK(p[0] == s[0] && p[1] == s[1] && p[2] == s[2]);
        }
    }
    return 0;
}

/* A background shape, the image, and a foreground shape keep their order. */
static int normal_document_order(void)
{
    Fixture f;
    unsigned char dst[8 * 8 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
        "<rect x='0' y='0' width='8' height='8' fill='#0a141e'/>"
        "<image href='mem:two' x='0' y='0' width='4' height='4'/>"
        "<rect x='4' y='0' width='4' height='8' fill='#c86432'/>"
        "</svg>";

    NsvgImage(g_source);
    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 8, 8, 32, 0, 0, 1));

    /* Opaque image texel over the background. */
    TASK_CHECK(same_rgba(at(dst, 1, 1, 32), 0, 200, 0, 255));
    /* Background shows past the image and outside the foreground rect. */
    TASK_CHECK(same_rgba(at(dst, 1, 5, 32), 10, 20, 30, 255));
    /* Foreground drawn after the image wins where they overlap. */
    TASK_CHECK(same_rgba(at(dst, 5, 1, 32), 200, 100, 50, 255));
    TASK_CHECK(same_rgba(at(dst, 5, 5, 32), 200, 100, 50, 255));
    return 0;
}

/* ------------------------------------------------------------------------- */
/* boundary                                                                  */
/* ------------------------------------------------------------------------- */

/* Slice must be clipped by its own local viewport even after a rotation: a
 * pixel inside the rotated AABB but outside the rotated rectangle stays
 * background.  tx/ty/scale are part of the chain. */
static int boundary_rotated_slice_clip(void)
{
    Fixture f;
    unsigned char dst[16 * 16 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
        "<rect x='0' y='0' width='8' height='8' fill='#0a141e'/>"
        "<image href='mem:two' x='0' y='2' width='8' height='4'"
        " preserveAspectRatio='xMidYMid slice' transform='rotate(45 4 4)'/>"
        "</svg>";
    /* Slice fills the 8x4 local viewport; the painted region is the fitted
     * source clipped to that viewport, i.e. local x 0..8, y 2..4.  After the
     * 45-degree rotation its AABB reaches user x ~1.17..8.24, y ~-0.24..6.83,
     * but pixel (15,2) sits at user (7.25,0.75): inside that AABB, yet outside
     * the rotated rectangle (inverse rotation lands at user (4,-0.60)).  An
     * axis-aligned clip would paint it; the local clip must leave background.
     *
     * Target mapping: target = scale * user + translate, scale = 2, tx = ty = 1. */
    const int px = 15, py = 2;

    NsvgImage(g_source);
    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 16, 16, 64, 1, 1, 2));

    /* Clip is the rotated local rectangle, not its axis-aligned box. */
    TASK_CHECK(same_rgba(at(dst, px, py, 64), 10, 20, 30, 255));
    /* The rotated rectangle does paint (the two source halves) near its centre. */
    TASK_CHECK(at(dst, 7, 7, 64)[3] == 255);
    TASK_CHECK(at(dst, 7, 7, 64)[0] == 0);   /* hidden corner red must not leak */
    return 0;
}

/* Premultiplying before interpolation keeps transparent corner colours out of
 * neighbouring pixels. */
static int boundary_hidden_color(void)
{
    Fixture f;
    unsigned char dst[8 * 8 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
        "<image href='mem:two' x='0' y='0' width='8' height='8'/>"
        "</svg>";
    int x, y;

    NsvgImage(g_source);
    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 8, 8, 32, 0, 0, 1));

    for (y = 0; y < 8; y++) {
        for (x = 0; x < 8; x++) {
            /* Source has no live red anywhere; any red is a hidden-colour leak. */
            TASK_CHECK(at(dst, x, y, 32)[0] == 0);
        }
    }
    return 0;
}

/* Sampling outside the source is clamped to its edge, so the last row/column
 * remains opaque instead of fading to transparent. */
static int boundary_edge_clamp(void)
{
    Fixture f;
    unsigned char dst[8 * 8 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
        "<image href='mem:two' x='0' y='0' width='8' height='8'/>"
        "</svg>";
    const unsigned char* p;

    NsvgImage(g_source);
    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 8, 8, 32, 0, 0, 1));

    p = at(dst, 7, 4, 32);
    TASK_CHECK(p[3] == 255);
    TASK_CHECK(p[2] > 100 && p[0] == 0);

    p = at(dst, 4, 7, 32);
    TASK_CHECK(p[3] == 255);
    return 0;
}

/* Non-finite or non-positive placement rectangles must fail without touching
 * the destination. */
static int boundary_invalid_viewport(void)
{
    Fixture f;
    unsigned char dst[8 * 8 * 4];
    unsigned char orig[8 * 8 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
        "<image href='mem:two' x='0' y='0' width='-4' height='4'/>"
        "</svg>";

    NsvgImage(g_source);
    fixture_init(&f);
    fill_sentinel(dst, 8, 8, 32, 0x5a);
    memcpy(orig, dst, sizeof(dst));
    TASK_CHECK(!parse_and_draw(svg, &f, dst, 8, 8, 32, 0, 0, 1));
    TASK_CHECK(buffer_matches(dst, orig, 8, 8, 32));
    TASK_CHECK(f.fetchCount == 0);
    return 0;
}

/* When the last image cannot be found, the caller's buffer survives and the
 * image borrowed earlier is released again. */
static int boundary_missing_last(void)
{
    Fixture f;
    unsigned char dst[8 * 8 * 4];
    unsigned char orig[8 * 8 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
        "<image href='mem:a' x='0' y='0' width='4' height='4'/>"
        "<image href='mem:missing' x='4' y='4' width='4' height='4'/>"
        "</svg>";

    NsvgImage(g_source);
    fixture_init(&f);
    f.failHref = "mem:missing";
    fill_sentinel(dst, 8, 8, 32, 0x77);
    memcpy(orig, dst, sizeof(dst));
    TASK_CHECK(!parse_and_draw(svg, &f, dst, 8, 8, 32, 0, 0, 1));
    TASK_CHECK(buffer_matches(dst, orig, 8, 8, 32));
    TASK_CHECK(f.releaseCount == 1);         /* the borrowed image was returned */
    TASK_CHECK(f.fetchCount == 2);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* compatibility                                                             */
/* ------------------------------------------------------------------------- */

/* Legacy nsvgParse/nsvgRasterize still render the vector shapes and simply
 * leave image pixels alone. */
static int compat_legacy_chain(void)
{
    char svg[512];
    NSVGimage* image;
    NSVGrasterizer* r;
    unsigned char dst[8 * 8 * 4];
    int shapes = 0, images = 0;
    NSVGshape* s;
    NSVGimageNode* n;

    NsvgImage(g_source);
    strcpy(svg,
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
        "<rect x='0' y='0' width='8' height='8' fill='#0a141e'/>"
        "<image href='mem:two' x='0' y='0' width='4' height='4'/>"
        "<rect x='4' y='0' width='4' height='8' fill='#c86432'/>"
        "</svg>");
    image = nsvgParse(svg, "px", 96.0f);
    TASK_CHECK(image != NULL);
    for (s = image->shapes; s != NULL; s = s->next)
        shapes++;
    TASK_CHECK(shapes == 2);
    for (n = image->images; n != NULL; n = n->next)
        images++;
    TASK_CHECK(images == 1);
    TASK_CHECK(image->images != NULL && image->images->next == NULL);

    r = nsvgCreateRasterizer();
    TASK_CHECK(r != NULL);
    nsvgRasterize(r, image, 0, 0, 1, dst, 8, 8, 32);
    /* Image was ignored by the legacy rasterizer, so the background shows. */
    TASK_CHECK(same_rgba(at(dst, 1, 1, 32), 10, 20, 30, 255));
    TASK_CHECK(same_rgba(at(dst, 5, 5, 32), 200, 100, 50, 255));
    nsvgDeleteRasterizer(r);
    nsvgDelete(image);
    return 0;
}

/* Parsing never calls the lookup callback; href wins over xlink:href. */
static int compat_href_precedence(void)
{
    Fixture f;
    char svg[512];
    NSVGimage* image;

    NsvgImage(g_source);
    fixture_init(&f);
    strcpy(svg,
        "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
        "<image href='mem:primary' xlink:href='mem:secondary'"
        " x='0' y='0' width='4' height='4'/>"
        "</svg>");
    f.parsing = 1;
    image = nsvgParseWithImages(svg, "px", 96.0f);
    f.parsing = 0;
    TASK_CHECK(image != NULL);
    TASK_CHECK(image->images != NULL);
    TASK_CHECK(strcmp(image->images->href, "mem:primary") == 0);
    TASK_CHECK(f.fetchDuringParse == 0);
    TASK_CHECK(f.fetchCount == 0);
    nsvgDelete(image);
    return 0;
}

/* Two different viewports referencing the same href borrow that image once
 * per drawing call and release it once at the end. */
static int compat_same_href_reuse(void)
{
    Fixture f;
    unsigned char dst[8 * 8 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
        "<image href='mem:two' x='0' y='0' width='4' height='4'/>"
        "<image href='mem:two' x='4' y='4' width='4' height='4'/>"
        "</svg>";

    NsvgImage(g_source);
    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 8, 8, 32, 0, 0, 1));
    TASK_CHECK(f.fetchCount == 1);
    TASK_CHECK(f.releaseCount == 1);
    /* Both placements actually rendered. */
    TASK_CHECK(same_rgba(at(dst, 1, 1, 32), 0, 200, 0, 255));
    TASK_CHECK(same_rgba(at(dst, 5, 5, 32), 0, 200, 0, 255));
    return 0;
}

/* Each drawing call looks the image up again, so replaced pixels are visible
 * and the previous borrow is released at the end of its call. */
static int compat_refetch_between_draws(void)
{
    Fixture f;
    unsigned char dst[4 * 4 * 4];
    unsigned char replaced[IMG_W * IMG_H * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
        "<image href='mem:two' x='0' y='0' width='4' height='4'/>"
        "</svg>";
    int i;

    NsvgImage(g_source);
    for (i = 0; i < IMG_W * IMG_H; i++) {
        unsigned char* p = replaced + (size_t)i * 4;
        p[0] = 255; p[1] = 0; p[2] = 255; p[3] = 255;
    }

    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 4, 4, 16, 0, 0, 1));
    TASK_CHECK(same_rgba(at(dst, 1, 1, 16), 0, 200, 0, 255));
    TASK_CHECK(f.fetchCount == 1 && f.releaseCount == 1);

    /* The caller swaps the pixel data; the next drawing call must see it. */
    f.pixels = replaced;
    f.fetchCount = 0;
    f.releaseCount = 0;
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 4, 4, 16, 0, 0, 1));
    TASK_CHECK(same_rgba(at(dst, 1, 1, 16), 255, 0, 255, 255));
    TASK_CHECK(f.fetchCount == 1 && f.releaseCount == 1);
    return 0;
}

/* An image's own opacity multiplies the premultiplied samples. */
static int compat_image_opacity(void)
{
    Fixture f;
    unsigned char dst[4 * 4 * 4];
    const char* svg =
        "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
        "<rect x='0' y='0' width='4' height='4' fill='#0a141e'/>"
        "<image href='mem:two' x='0' y='0' width='4' height='4' opacity='0.5'/>"
        "</svg>";
    const unsigned char* p;

    NsvgImage(g_source);
    fixture_init(&f);
    memset(dst, 0, sizeof(dst));
    TASK_CHECK(parse_and_draw(svg, &f, dst, 4, 4, 16, 0, 0, 1));

    /* Green source (0,200,0) at 50% over background (10,20,30):
     *   premul = 0.5*src + 0.5*background -> (5,110,15), opaque. */
    p = at(dst, 1, 1, 16);
    TASK_CHECK(p[3] == 255);
    TASK_CHECK(abs((int)p[0] - 5) <= 2);
    TASK_CHECK(abs((int)p[1] - 110) <= 3);
    TASK_CHECK(abs((int)p[2] - 15) <= 2);
    return 0;
}

/* A document without images keeps the existing shape-only behaviour. */
static int compat_no_images(void)
{
    char svg[512];
    NSVGimage* image;
    NSVGrasterizer* r;
    unsigned char dst[4 * 4 * 4];
    int shapes = 0;
    NSVGshape* s;

    strcpy(svg,
        "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
        "<rect x='0' y='0' width='4' height='4' fill='#0a141e'/>"
        "</svg>");
    image = nsvgParseWithImages(svg, "px", 96.0f);
    TASK_CHECK(image != NULL);
    TASK_CHECK(image->images == NULL);
    for (s = image->shapes; s != NULL; s = s->next)
        shapes++;
    TASK_CHECK(shapes == 1);

    r = nsvgCreateRasterizer();
    TASK_CHECK(r != NULL);
    nsvgRasterize(r, image, 0, 0, 1, dst, 4, 4, 16);
    TASK_CHECK(same_rgba(at(dst, 1, 1, 16), 10, 20, 30, 255));
    nsvgDeleteRasterizer(r);
    nsvgDelete(image);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Registration                                                              */
/* ------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "normal", "identity_placement", normal_identity },
    { "normal", "offset_and_scale", normal_offset_scale },
    { "normal", "meet_padding", normal_meet_padding },
    { "normal", "document_order", normal_document_order },

    { "boundary", "rotated_slice_clip", boundary_rotated_slice_clip },
    { "boundary", "hidden_color_premultiply", boundary_hidden_color },
    { "boundary", "source_edge_clamp", boundary_edge_clamp },
    { "boundary", "invalid_viewport_preserves_buffer", boundary_invalid_viewport },
    { "boundary", "missing_last_image_preserves_buffer", boundary_missing_last },

    { "compatibility", "legacy_vector_chain", compat_legacy_chain },
    { "compatibility", "href_precedence_and_lazy_parse", compat_href_precedence },
    { "compatibility", "same_href_reuse", compat_same_href_reuse },
    { "compatibility", "refetch_between_draws", compat_refetch_between_draws },
    { "compatibility", "image_opacity", compat_image_opacity },
    { "compatibility", "no_images_unchanged", compat_no_images },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
