// Regression tests for the reusable palette quantization session.
//
// The reference quantizer below is an independent full-image
// reimplementation of the specified algorithm (alpha compositing,
// nearest palette color with smaller-index ties, mirrored
// Floyd-Steinberg diffusion with signed fixed-point rounding). Every
// incremental session result is cross-checked against it byte for
// byte.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OLIVEC_IMPLEMENTATION
#include "olive.c"

#include "task_support/check.h"

#define REF_SCALE 16

// Independent copy of the documented rounding rule: nearest, ties
// away from zero, with an explicit branch for negative values.
static int ref_round16(int numerator, int weight)
{
    int value = numerator*weight;
    if (value >= 0) return (value + 8)/16;
    return -((-value + 8)/16);
}

static void ref_quantize(Olivec_Canvas oc, const uint32_t *palette,
                         size_t palette_count, uint32_t background,
                         uint8_t *out, size_t out_stride)
{
    int W = (int) oc.width;
    int H = (int) oc.height;
    int *cur = (int *) calloc((size_t) 3*W, sizeof(int));
    int *nxt = (int *) calloc((size_t) 3*W, sizeof(int));
    if (!cur || !nxt) {
        free(cur);
        free(nxt);
        exit(2);
    }

    for (int y = 0; y < H; ++y) {
        for (int i = 0; i < 3*W; ++i) nxt[i] = 0;
        int mirrored = (y & 1) != 0;
        for (int xx = 0; xx < W; ++xx) {
            int x = mirrored ? (W - 1 - xx) : xx;
            uint32_t px = OLIVEC_PIXEL(oc, x, y);
            unsigned sa = OLIVEC_ALPHA(px);
            int cr = (int) ((OLIVEC_RED(background)*(255 - sa) +
                             OLIVEC_RED(px)*sa)/255);
            int cg = (int) ((OLIVEC_GREEN(background)*(255 - sa) +
                             OLIVEC_GREEN(px)*sa)/255);
            int cb = (int) ((OLIVEC_BLUE(background)*(255 - sa) +
                             OLIVEC_BLUE(px)*sa)/255);
            int r = cr*REF_SCALE + cur[3*x + 0];
            int g = cg*REF_SCALE + cur[3*x + 1];
            int b = cb*REF_SCALE + cur[3*x + 2];

            size_t best = 0;
            int64_t best_dist = 0;
            for (size_t i = 0; i < palette_count; ++i) {
                int pr = (int) OLIVEC_RED(palette[i])*REF_SCALE;
                int pg = (int) OLIVEC_GREEN(palette[i])*REF_SCALE;
                int pb = (int) OLIVEC_BLUE(palette[i])*REF_SCALE;
                int dr = r - pr, dg = g - pg, db = b - pb;
                int64_t dist = (int64_t) dr*dr + (int64_t) dg*dg +
                               (int64_t) db*db;
                if (i == 0 || dist < best_dist) { // strict: ties keep lower index
                    best_dist = dist;
                    best = i;
                }
            }
            out[(size_t) y*out_stride + x] = (uint8_t) best;

            int dr = r - (int) OLIVEC_RED(palette[best])*REF_SCALE;
            int dg = g - (int) OLIVEC_GREEN(palette[best])*REF_SCALE;
            int db = b - (int) OLIVEC_BLUE(palette[best])*REF_SCALE;

            int x_right = mirrored ? x - 1 : x + 1;
            int x_left  = mirrored ? x + 1 : x - 1;
            if (0 <= x_right && x_right < W) {
                nxt[3*x_right + 0] += ref_round16(dr, 7);
                nxt[3*x_right + 1] += ref_round16(dg, 7);
                nxt[3*x_right + 2] += ref_round16(db, 7);
            }
            if (y + 1 < H) {
                if (0 <= x_left && x_left < W) {
                    nxt[3*x_left + 0] += ref_round16(dr, 3);
                    nxt[3*x_left + 1] += ref_round16(dg, 3);
                    nxt[3*x_left + 2] += ref_round16(db, 3);
                }
                nxt[3*x + 0] += ref_round16(dr, 5);
                nxt[3*x + 1] += ref_round16(dg, 5);
                nxt[3*x + 2] += ref_round16(db, 5);
                if (0 <= x_right && x_right < W) {
                    nxt[3*x_right + 0] += ref_round16(dr, 1);
                    nxt[3*x_right + 1] += ref_round16(dg, 1);
                    nxt[3*x_right + 2] += ref_round16(db, 1);
                }
            }
        }
        int *swap = cur;
        cur = nxt;
        nxt = swap;
    }
    free(cur);
    free(nxt);
}

// Deterministic LCG so every run is reproducible.
static uint32_t rng_state;
static uint32_t rng_next(void)
{
    rng_state = rng_state*1103515245u + 12345u;
    return rng_state;
}

static void random_rgba(uint32_t *pixels, size_t count, uint32_t seed)
{
    rng_state = seed;
    for (size_t i = 0; i < count; ++i) {
        uint32_t r = rng_next() & 0xFF;
        uint32_t g = rng_next() & 0xFF;
        uint32_t b = rng_next() & 0xFF;
        // Bias the alpha draw so 0, 255 and partial coverage all show up.
        uint32_t a;
        switch (rng_next() % 5) {
            case 0: a = 0; break;
            case 1: a = 255; break;
            case 2: a = 128; break;
            default: a = rng_next() & 0xFF; break;
        }
        pixels[i] = OLIVEC_RGBA(r, g, b, a);
    }
}

static const uint32_t palette16[16] = {
    OLIVEC_RGBA(0,   0,   0,   255),
    OLIVEC_RGBA(17,  17,  17,  255),
    OLIVEC_RGBA(34,  34,  34,  255),
    OLIVEC_RGBA(51,  51,  51,  255),
    OLIVEC_RGBA(68,  68,  68,  255),
    OLIVEC_RGBA(85,  85,  85,  255),
    OLIVEC_RGBA(102, 102, 102, 255),
    OLIVEC_RGBA(119, 119, 119, 255),
    OLIVEC_RGBA(136, 136, 136, 255),
    OLIVEC_RGBA(153, 153, 153, 255),
    OLIVEC_RGBA(170, 170, 170, 255),
    OLIVEC_RGBA(187, 187, 187, 255),
    OLIVEC_RGBA(204, 204, 204, 255),
    OLIVEC_RGBA(221, 221, 221, 255),
    OLIVEC_RGBA(238, 238, 238, 255),
    OLIVEC_RGBA(255, 255, 255, 255),
};

#define IDX_SENTINEL 0xA5

static uint8_t *make_index_buffer(size_t width, size_t height, size_t stride)
{
    (void) width;
    uint8_t *buf = (uint8_t *) malloc(height*stride);
    if (!buf) exit(2);
    memset(buf, IDX_SENTINEL, height*stride);
    return buf;
}

// Compare the width bytes of every row against the reference output.
static int buffers_match(const uint8_t *a, const uint8_t *b,
                         size_t width, size_t height, size_t stride)
{
    for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
            if (a[y*stride + x] != b[y*stride + x]) return 0;
        }
    }
    return 1;
}

// Padding columns must never be touched.
static int padding_intact(const uint8_t *buf, size_t width, size_t height,
                          size_t stride)
{
    for (size_t y = 0; y < height; ++y) {
        for (size_t x = width; x < stride; ++x) {
            if (buf[y*stride + x] != IDX_SENTINEL) return 0;
        }
    }
    return 1;
}

// Verify the session-reported changed row range against a raw byte
// diff of the two index buffers.
static int range_matches_diff(const uint8_t *before, const uint8_t *after,
                              size_t width, size_t height, size_t stride,
                              int y1, int y2)
{
    int expect_y1 = -1, expect_y2 = -1;
    for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
            if (before[y*stride + x] != after[y*stride + x]) {
                if (expect_y1 < 0) expect_y1 = (int) y;
                expect_y2 = (int) y;
                break;
            }
        }
    }
    if (expect_y1 < 0) return y1 == 1 && y2 == 0;
    return y1 == expect_y1 && y2 == expect_y2;
}

// ------------------------------------------------------------------
// full_render
// ------------------------------------------------------------------

static int case_full_matches_reference(void)
{
    enum { W = 9, H = 7, STRIDE = W + 2 };
    uint32_t pixels[W*H];
    random_rgba(pixels, W*H, 0x1234abcd);
    Olivec_Canvas oc = olivec_canvas(pixels, W, H, W);

    uint8_t *got = make_index_buffer(W, H, STRIDE);
    uint8_t *ref = make_index_buffer(W, H, STRIDE);
    int *scratch = (int *) malloc(sizeof(int)*
                                  olivec_quant_scratch_ints(W, H));
    TASK_CHECK(scratch != NULL);

    Olivec_Quant_Session q = {0};
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16,
                                  OLIVEC_RGBA(32, 32, 32, 255),
                                  got, STRIDE, scratch,
                                  olivec_quant_scratch_ints(W, H)) == 0);

    // A fresh session must process the whole image even when the
    // caller hands in a small rectangle.
    int y1, y2;
    TASK_CHECK(olivec_quant_update(&q, 2, 2, 1, 1, &y1, &y2) == 0);
    TASK_CHECK(y1 == 0 && y2 == H - 1);

    ref_quantize(oc, palette16, 16, OLIVEC_RGBA(32, 32, 32, 255),
                 ref, STRIDE);
    TASK_CHECK(buffers_match(got, ref, W, H, STRIDE));
    TASK_CHECK(padding_intact(got, W, H, STRIDE));

    free(got); free(ref); free(scratch);
    return 0;
}

static int case_alpha_compositing(void)
{
    enum { W = 4, H = 1 };
    uint32_t pixels[W] = {
        0x00000000u,                       // fully transparent
        OLIVEC_RGBA(255, 0, 0, 255),       // fully opaque
        OLIVEC_RGBA(255, 0, 0, 100),       // mostly transparent red
        OLIVEC_RGBA(10, 20, 30, 64),       // partial coverage
    };
    Olivec_Canvas oc = olivec_canvas(pixels, W, H, W);
    uint32_t bg = OLIVEC_RGBA(0, 0, 0, 255);
    uint32_t palette[4] = {
        OLIVEC_RGBA(0, 0, 0, 255),
        OLIVEC_RGBA(255, 0, 0, 255),
        OLIVEC_RGBA(0, 255, 0, 255),
        OLIVEC_RGBA(255, 255, 255, 255),
    };

    uint8_t *got = make_index_buffer(W, H, W);
    uint8_t *ref = make_index_buffer(W, H, W);
    int scratch[64];
    Olivec_Quant_Session q = {0};
    TASK_CHECK(olivec_quant_begin(&q, oc, palette, 4, bg, got, W,
                                  scratch, 64) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, W, H, NULL, NULL) == 0);
    ref_quantize(oc, palette, 4, bg, ref, W);
    TASK_CHECK(buffers_match(got, ref, W, H, W));

    // Explicit expectations for the error-free leading pixels:
    // transparent -> background black (idx 0); opaque red -> red (idx 1).
    TASK_CHECK(got[0] == 0);
    TASK_CHECK(got[1] == 1);

    // The same pixels over a white background must composite against
    // that background: transparent now becomes white (idx 3).
    uint8_t *got2 = make_index_buffer(W, H, W);
    uint8_t *ref2 = make_index_buffer(W, H, W);
    Olivec_Quant_Session q2 = {0};
    TASK_CHECK(olivec_quant_begin(&q2, oc, palette, 4,
                                  OLIVEC_RGBA(255, 255, 255, 255),
                                  got2, W, scratch, 64) == 0);
    TASK_CHECK(olivec_quant_update(&q2, 0, 0, W, H, NULL, NULL) == 0);
    ref_quantize(oc, palette, 4, OLIVEC_RGBA(255, 255, 255, 255),
                 ref2, W);
    TASK_CHECK(buffers_match(got2, ref2, W, H, W));
    TASK_CHECK(got2[0] == 3);

    free(got); free(ref); free(got2); free(ref2);
    return 0;
}

static int case_minimal_palette_tie(void)
{
    // Two entries: black and (254,254,254). A (127,127,127) pixel is
    // exactly equidistant (127 == 254-127); the smaller index wins.
    uint32_t palette[2] = {
        OLIVEC_RGBA(0, 0, 0, 255),
        OLIVEC_RGBA(254, 254, 254, 255),
    };
    uint32_t pixels[2] = {
        OLIVEC_RGBA(127, 127, 127, 255), // exact tie -> index 0
        OLIVEC_RGBA(128, 128, 128, 255), // 128 vs 126 -> index 1
    };
    Olivec_Canvas oc = olivec_canvas(pixels, 2, 1, 2);
    uint8_t got[2] = {IDX_SENTINEL, IDX_SENTINEL};
    uint8_t ref[2] = {IDX_SENTINEL, IDX_SENTINEL};
    int scratch[32];
    Olivec_Quant_Session q = {0};
    TASK_CHECK(olivec_quant_begin(&q, oc, palette, 2, palette[0],
                                  got, 2, scratch, 32) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, 2, 1, NULL, NULL) == 0);
    ref_quantize(oc, palette, 2, palette[0], ref, 2);
    TASK_CHECK(got[0] == 0 && got[1] == 1);
    TASK_CHECK(buffers_match(got, ref, 2, 1, 2));
    return 0;
}

static int case_negative_rounding_rule(void)
{
    // Nearest, ties away from zero, including explicit negatives.
    TASK_CHECK(olivec_quant_round16(0, 7) == 0);
    TASK_CHECK(olivec_quant_round16(1, 7) == 0);    // 7/16 -> 0
    TASK_CHECK(olivec_quant_round16(-1, 7) == 0);   // -7/16 -> 0
    TASK_CHECK(olivec_quant_round16(2, 7) == 1);    // 14/16 -> 1
    TASK_CHECK(olivec_quant_round16(-2, 7) == -1);  // -14/16 -> -1
    TASK_CHECK(olivec_quant_round16(3, 3) == 1);    // 9/16 -> 1
    TASK_CHECK(olivec_quant_round16(-3, 3) == -1);  // -9/16 -> -1
    TASK_CHECK(olivec_quant_round16(8, 1) == 1);    // tie +8/16 -> +1
    TASK_CHECK(olivec_quant_round16(-8, 1) == -1);  // tie -8/16 -> -1
    TASK_CHECK(olivec_quant_round16(-16, 1) == -1);
    TASK_CHECK(olivec_quant_round16(-32, 5) == -10);
    TASK_CHECK(olivec_quant_round16(32, 5) == 10);
    return 0;
}

// ------------------------------------------------------------------
// bounded_updates
// ------------------------------------------------------------------

// Full pipeline helper: run an incremental update and prove it is
// bit-identical to a from-scratch full-image reference.
static int incremental_pipeline(int W, int H, int dx, int dy, int dw, int dh,
                                uint32_t seed, uint32_t background)
{
    size_t stride = (size_t) W + 3;
    uint32_t *pixels = (uint32_t *) malloc(sizeof(uint32_t)*(size_t) W*H);
    TASK_CHECK(pixels != NULL);
    random_rgba(pixels, (size_t) W*H, seed);

    uint8_t *got = make_index_buffer((size_t) W, (size_t) H, stride);
    uint8_t *ref = make_index_buffer((size_t) W, (size_t) H, stride);
    uint8_t *before = make_index_buffer((size_t) W, (size_t) H, stride);
    int *scratch = (int *) malloc(sizeof(int)*
                                  olivec_quant_scratch_ints((size_t) W, (size_t) H));
    TASK_CHECK(scratch != NULL);

    Olivec_Canvas oc = olivec_canvas(pixels, (size_t) W, (size_t) H, (size_t) W);
    Olivec_Quant_Session q = {0};
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, background,
                                  got, stride, scratch,
                                  olivec_quant_scratch_ints((size_t) W, (size_t) H)) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, W, H, NULL, NULL) == 0);
    ref_quantize(oc, palette16, 16, background, ref, stride);
    TASK_CHECK(buffers_match(got, ref, (size_t) W, (size_t) H, stride));

    // Modify the dirty rectangle, remember the pre-update indices.
    random_rgba(pixels, (size_t) W*H, seed ^ 0x5a5a5a5a);
    // Restore pixels outside the dirty rectangle.
    uint32_t *original = (uint32_t *) malloc(sizeof(uint32_t)*(size_t) W*H);
    TASK_CHECK(original != NULL);
    random_rgba(original, (size_t) W*H, seed);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            if (!(dx <= x && x < dx + dw && dy <= y && y < dy + dh)) {
                pixels[y*W + x] = original[y*W + x];
            }
        }
    }
    free(original);
    memcpy(before, got, (size_t) H*stride);

    int y1, y2;
    TASK_CHECK(olivec_quant_update(&q, dx, dy, dw, dh, &y1, &y2) == 0);

    uint8_t *ref_after = make_index_buffer((size_t) W, (size_t) H, stride);
    ref_quantize(oc, palette16, 16, background, ref_after, stride);
    TASK_CHECK(buffers_match(got, ref_after, (size_t) W, (size_t) H, stride));
    TASK_CHECK(range_matches_diff(before, got, (size_t) W, (size_t) H,
                                  stride, y1, y2));
    TASK_CHECK(padding_intact(got, (size_t) W, (size_t) H, stride));

    free(pixels); free(got); free(ref); free(before);
    free(ref_after); free(scratch);
    return 0;
}

static int case_interior_update(void)
{
    return incremental_pipeline(8, 6, 3, 2, 2, 2, 0xabcdef01,
                                OLIVEC_RGBA(40, 40, 40, 255));
}

static int case_right_edge_update(void)
{
    // Dirty rectangle ends exactly on the right canvas edge: error
    // aimed past the edge must be dropped, not wrapped.
    return incremental_pipeline(8, 6, 6, 1, 2, 3, 0x0badf00d,
                                OLIVEC_RGBA(10, 20, 30, 255));
}

static int case_bottom_edge_update(void)
{
    // Dirty rectangle ends exactly on the bottom canvas edge.
    return incremental_pipeline(8, 6, 2, 4, 3, 2, 0x5151a5a5,
                                OLIVEC_RGBA(70, 70, 70, 255));
}

static int case_propagation_without_index_change(void)
{
    // Hand-built case with a black/red palette (only the red channel
    // can differ, so the squared distance reduces to red alone).
    // Row 0 changes red 100 -> 120: both quantize to black (index 0),
    // so the changed pixel's own index does not move. Its error does
    // though, and flips row 1 (red 95) from black to red.
    enum { W = 1, H = 3 };
    uint32_t before_px[W*H] = {
        OLIVEC_RGBA(100, 0, 0, 255),
        OLIVEC_RGBA(95, 0, 0, 255),
        OLIVEC_RGBA(0, 0, 0, 255),
    };
    uint32_t after_px[W*H] = {
        OLIVEC_RGBA(120, 0, 0, 255),
        OLIVEC_RGBA(95, 0, 0, 255),
        OLIVEC_RGBA(0, 0, 0, 255),
    };
    uint32_t palette[2] = {
        OLIVEC_RGBA(0, 0, 0, 255),
        OLIVEC_RGBA(255, 0, 0, 255),
    };
    uint32_t bg = palette[0];

    uint8_t ref_before[3] = {9, 9, 9};
    uint8_t ref_after[3] = {9, 9, 9};
    ref_quantize(olivec_canvas(before_px, W, H, W), palette, 2, bg,
                 ref_before, W);
    ref_quantize(olivec_canvas(after_px, W, H, W), palette, 2, bg,
                 ref_after, W);

    // The premise of the test must hold.
    TASK_CHECK(ref_before[0] == 0 && ref_after[0] == 0);
    TASK_CHECK(ref_before[1] == 0 && ref_after[1] == 1);

    uint8_t got[3] = {9, 9, 9};
    int scratch[64];
    Olivec_Quant_Session q = {0};
    Olivec_Canvas oc = olivec_canvas(before_px, W, H, W);
    TASK_CHECK(olivec_quant_begin(&q, oc, palette, 2, bg, got, W,
                                  scratch, 64) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, W, H, NULL, NULL) == 0);
    TASK_CHECK(buffers_match(got, ref_before, W, H, W));

    before_px[0] = after_px[0];
    int y1, y2;
    TASK_CHECK(olivec_quant_update(&q, 0, 0, 1, 1, &y1, &y2) == 0);
    TASK_CHECK(buffers_match(got, ref_after, W, H, W));
    // Row 0 itself produced no index change; the first changed row is
    // row 1, reached purely through error propagation.
    TASK_CHECK(y1 == 1 && y2 >= 1);
    return 0;
}

static int case_invisible_change_stops_early(void)
{
    // Two different RGBA values composite to the same RGB over a white
    // background: opaque white and fully transparent black. Nothing
    // downstream can differ, so the update reports no changed rows and
    // leaves every index byte untouched.
    enum { W = 4, H = 4 };
    uint32_t pixels[W*H];
    random_rgba(pixels, W*H, 0x77777777);
    pixels[2*W + 1] = OLIVEC_RGBA(255, 255, 255, 255);
    uint32_t bg = OLIVEC_RGBA(255, 255, 255, 255);

    uint8_t *got = make_index_buffer(W, H, W);
    int *scratch = (int *) malloc(sizeof(int)*
                                  olivec_quant_scratch_ints(W, H));
    TASK_CHECK(scratch != NULL);
    Olivec_Quant_Session q = {0};
    Olivec_Canvas oc = olivec_canvas(pixels, W, H, W);
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, bg, got, W,
                                  scratch,
                                  olivec_quant_scratch_ints(W, H)) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, W, H, NULL, NULL) == 0);

    uint8_t *saved = make_index_buffer(W, H, W);
    memcpy(saved, got, (size_t) W*H);

    pixels[2*W + 1] = 0x00000000u; // same composited result
    int y1 = -123, y2 = -123;
    TASK_CHECK(olivec_quant_update(&q, 1, 2, 1, 1, &y1, &y2) == 0);
    TASK_CHECK(y1 == 1 && y2 == 0);
    TASK_CHECK(memcmp(got, saved, (size_t) W*H) == 0);

    uint8_t *ref = make_index_buffer(W, H, W);
    ref_quantize(oc, palette16, 16, bg, ref, W);
    TASK_CHECK(buffers_match(got, ref, W, H, W));

    free(got); free(saved); free(ref); free(scratch);
    return 0;
}

static int case_repeated_updates_in_one_session(void)
{
    // Several sequential dirty-rectangle updates against one session;
    // every intermediate result must equal a from-scratch reference.
    enum { W = 11, H = 9 };
    size_t stride = W + 2;
    uint32_t *pixels = (uint32_t *) malloc(sizeof(uint32_t)*(size_t) W*H);
    TASK_CHECK(pixels != NULL);
    random_rgba(pixels, W*H, 0x2024cafe);

    uint8_t *got = make_index_buffer(W, H, stride);
    uint8_t *ref = make_index_buffer(W, H, stride);
    uint8_t *before = make_index_buffer(W, H, stride);
    int *scratch = (int *) malloc(sizeof(int)*
                                  olivec_quant_scratch_ints(W, H));
    TASK_CHECK(scratch != NULL);

    uint32_t bg = OLIVEC_RGBA(25, 60, 90, 255);
    Olivec_Canvas oc = olivec_canvas(pixels, W, H, W);
    Olivec_Quant_Session q = {0};
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, bg, got, stride,
                                  scratch,
                                  olivec_quant_scratch_ints(W, H)) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, W, H, NULL, NULL) == 0);
    ref_quantize(oc, palette16, 16, bg, ref, stride);
    TASK_CHECK(buffers_match(got, ref, W, H, stride));

    struct { int x, y, w, h; } edits[] = {
        {8, 6, 3, 3},   // bottom-right corner, clamped
        {0, 0, 2, 2},   // top-left corner
        {4, 3, 3, 2},   // interior
        {-1, 7, 4, 4},  // straddles left and bottom edges
        {9, -1, 5, 3},  // straddles right and top edges
        {2, 1, 1, 1},   // single pixel
    };
    for (size_t e = 0; e < sizeof(edits)/sizeof(edits[0]); ++e) {
        rng_state = 0x1000 + (uint32_t) e*7919u;
        // Repaint the (clamped) rectangle with fresh random pixels.
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                if (edits[e].x <= x && x < edits[e].x + edits[e].w &&
                    edits[e].y <= y && y < edits[e].y + edits[e].h) {
                    pixels[y*W + x] = OLIVEC_RGBA(rng_next() & 0xFF,
                                                  rng_next() & 0xFF,
                                                  rng_next() & 0xFF,
                                                  rng_next() & 0xFF);
                }
            }
        }
        memcpy(before, got, (size_t) H*stride);
        int y1, y2;
        TASK_CHECK(olivec_quant_update(&q, edits[e].x, edits[e].y,
                                       edits[e].w, edits[e].h,
                                       &y1, &y2) == 0);
        ref_quantize(oc, palette16, 16, bg, ref, stride);
        TASK_CHECK(buffers_match(got, ref, W, H, stride));
        TASK_CHECK(range_matches_diff(before, got, W, H, stride, y1, y2));
        TASK_CHECK(padding_intact(got, W, H, stride));
    }

    free(pixels); free(got); free(ref); free(before); free(scratch);
    return 0;
}

// ------------------------------------------------------------------
// compatibility
// ------------------------------------------------------------------

static int case_invalid_arguments(void)
{
    uint32_t pixels[4] = {0};
    Olivec_Canvas oc = olivec_canvas(pixels, 2, 2, 2);
    uint8_t indices[4] = {0};
    int scratch[64];
    Olivec_Quant_Session q = {0};

    TASK_CHECK(olivec_quant_begin(NULL, oc, palette16, 16, palette16[0],
                                  indices, 2, scratch, 64) == -1);
    TASK_CHECK(olivec_quant_begin(&q, oc, NULL, 16, palette16[0],
                                  indices, 2, scratch, 64) == -1);
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 0, palette16[0],
                                  indices, 2, scratch, 64) == -1);
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 257, palette16[0],
                                  indices, 2, scratch, 64) == -1);
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, palette16[0],
                                  indices, 1, scratch, 64) == -1);
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, palette16[0],
                                  indices, 2, scratch, 3) == -1);
    Olivec_Canvas null_oc = OLIVEC_CANVAS_NULL;
    TASK_CHECK(olivec_quant_begin(&q, null_oc, palette16, 16, palette16[0],
                                  indices, 2, scratch, 64) == -1);
    return 0;
}

static int case_config_changes_reset_state(void)
{
    enum { W = 6, H = 5 };
    size_t stride = W + 1;
    uint32_t pixels[W*H];
    random_rgba(pixels, W*H, 0x11223344);
    Olivec_Canvas oc = olivec_canvas(pixels, W, H, W);

    uint8_t *got = make_index_buffer(W, H, stride);
    uint8_t *ref = make_index_buffer(W, H, stride);
    int *scratch = (int *) malloc(sizeof(int)*
                                  olivec_quant_scratch_ints(W, H));
    TASK_CHECK(scratch != NULL);
    Olivec_Quant_Session q = {0};

    uint32_t bg1 = OLIVEC_RGBA(10, 10, 10, 255);
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, bg1, got, stride,
                                  scratch,
                                  olivec_quant_scratch_ints(W, H)) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, W, H, NULL, NULL) == 0);

    // Background change: propagation state must be dropped, so even a
    // tiny dirty rectangle produces the same result as a full rerun.
    uint32_t bg2 = OLIVEC_RGBA(200, 100, 40, 255);
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, bg2, got, stride,
                                  scratch,
                                  olivec_quant_scratch_ints(W, H)) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, 1, 1, NULL, NULL) == 0);
    ref_quantize(oc, palette16, 16, bg2, ref, stride);
    TASK_CHECK(buffers_match(got, ref, W, H, stride));

    // Palette pointer change likewise forces a full recompute.
    uint32_t other_palette[16];
    for (int i = 0; i < 16; ++i) {
        other_palette[i] = OLIVEC_RGBA((uint32_t) (255 - i*17),
                                       (uint32_t) (i*17), 90, 255);
    }
    TASK_CHECK(olivec_quant_begin(&q, oc, other_palette, 16, bg2, got,
                                  stride, scratch,
                                  olivec_quant_scratch_ints(W, H)) == 0);
    TASK_CHECK(olivec_quant_update(&q, 1, 1, 1, 1, NULL, NULL) == 0);
    ref_quantize(oc, other_palette, 16, bg2, ref, stride);
    TASK_CHECK(buffers_match(got, ref, W, H, stride));

    // In-place palette content edit with the same pointer: the session
    // cannot detect it, so invalidate() must force the recompute.
    uint32_t mutable_palette[16];
    memcpy(mutable_palette, palette16, sizeof(mutable_palette));
    TASK_CHECK(olivec_quant_begin(&q, oc, mutable_palette, 16, bg2, got,
                                  stride, scratch,
                                  olivec_quant_scratch_ints(W, H)) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, W, H, NULL, NULL) == 0);
    mutable_palette[7] = OLIVEC_RGBA(255, 0, 255, 255);
    olivec_quant_invalidate(&q);
    TASK_CHECK(olivec_quant_update(&q, 2, 2, 1, 1, NULL, NULL) == 0);
    ref_quantize(oc, mutable_palette, 16, bg2, ref, stride);
    TASK_CHECK(buffers_match(got, ref, W, H, stride));

    // Geometry change with a fresh canvas/scratch: again full rerun.
    enum { W2 = 4, H2 = 4 };
    uint32_t pixels2[W2*H2];
    random_rgba(pixels2, W2*H2, 0x99887766);
    Olivec_Canvas oc2 = olivec_canvas(pixels2, W2, H2, W2);
    uint8_t *got2 = make_index_buffer(W2, H2, W2);
    uint8_t *ref2 = make_index_buffer(W2, H2, W2);
    int scratch2[256];
    TASK_CHECK(olivec_quant_begin(&q, oc2, palette16, 16, bg2, got2, W2,
                                  scratch2, 256) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, 1, 1, NULL, NULL) == 0);
    ref_quantize(oc2, palette16, 16, bg2, ref2, W2);
    TASK_CHECK(buffers_match(got2, ref2, W2, H2, W2));

    free(got); free(ref); free(got2); free(ref2); free(scratch);
    return 0;
}

static int case_subcanvas_and_padding(void)
{
    // Parent canvas with its own stride; the session only ever sees
    // the subview, in the view's own coordinates.
    enum { PW = 10, PH = 8, VW = 5, VH = 4, OSTRIDE = 8 };
    uint32_t parent[PW*PH];
    for (int i = 0; i < PW*PH; ++i) parent[i] = OLIVEC_RGBA(18, 52, 86, 255);

    Olivec_Canvas view = olivec_subcanvas(olivec_canvas(parent, PW, PH, PW),
                                          2, 1, VW, VH);
    TASK_CHECK(view.width == VW && view.height == VH);
    TASK_CHECK(view.stride == PW);
    // Fill through OLIVEC_PIXEL so the parent stride is respected.
    rng_state = 0xfeedface;
    for (int y = 0; y < VH; ++y) {
        for (int x = 0; x < VW; ++x) {
            OLIVEC_PIXEL(view, x, y) = OLIVEC_RGBA(rng_next() & 0xFF,
                                                   rng_next() & 0xFF,
                                                   rng_next() & 0xFF,
                                                   255);
        }
    }

    uint8_t *got = make_index_buffer(VW, VH, OSTRIDE);
    uint8_t *ref = make_index_buffer(VW, VH, OSTRIDE);
    int *scratch = (int *) malloc(sizeof(int)*
                                  olivec_quant_scratch_ints(VW, VH));
    TASK_CHECK(scratch != NULL);
    uint32_t bg = OLIVEC_RGBA(0, 0, 0, 255);
    Olivec_Quant_Session q = {0};
    TASK_CHECK(olivec_quant_begin(&q, view, palette16, 16, bg, got, OSTRIDE,
                                  scratch,
                                  olivec_quant_scratch_ints(VW, VH)) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, VW, VH, NULL, NULL) == 0);
    ref_quantize(view, palette16, 16, bg, ref, OSTRIDE);
    TASK_CHECK(buffers_match(got, ref, VW, VH, OSTRIDE));
    TASK_CHECK(padding_intact(got, VW, VH, OSTRIDE));

    // Local edit expressed in view coordinates.
    uint8_t *before = make_index_buffer(VW, VH, OSTRIDE);
    memcpy(before, got, (size_t) VH*OSTRIDE);
    OLIVEC_PIXEL(view, 1, 1) = OLIVEC_RGBA(250, 5, 5, 200);
    OLIVEC_PIXEL(view, 2, 1) = OLIVEC_RGBA(5, 250, 5, 128);
    int y1, y2;
    TASK_CHECK(olivec_quant_update(&q, 1, 1, 2, 1, &y1, &y2) == 0);
    ref_quantize(view, palette16, 16, bg, ref, OSTRIDE);
    TASK_CHECK(buffers_match(got, ref, VW, VH, OSTRIDE));
    TASK_CHECK(range_matches_diff(before, got, VW, VH, OSTRIDE, y1, y2));
    TASK_CHECK(padding_intact(got, VW, VH, OSTRIDE));

    // Parent pixels outside the view must be untouched throughout.
    TASK_CHECK(parent[0] == (uint32_t) OLIVEC_RGBA(18, 52, 86, 255));
    TASK_CHECK(parent[PW*PH - 1] == (uint32_t) OLIVEC_RGBA(18, 52, 86, 255));
    TASK_CHECK(parent[1*PW + 0] == (uint32_t) OLIVEC_RGBA(18, 52, 86, 255));
    TASK_CHECK(parent[1*PW + (PW - 1)] ==
               (uint32_t) OLIVEC_RGBA(18, 52, 86, 255));

    free(got); free(ref); free(before); free(scratch);
    return 0;
}

static int case_storage_swap_forces_rerun(void)
{
    enum { W = 7, H = 6 };
    size_t stride = W + 1;
    uint32_t pixels[W*H];
    random_rgba(pixels, W*H, 0xc0ffee);
    Olivec_Canvas oc = olivec_canvas(pixels, W, H, W);
    uint32_t bg = OLIVEC_RGBA(12, 34, 56, 255);

    size_t nints = olivec_quant_scratch_ints(W, H);
    int *scratch = (int *) malloc(sizeof(int)*nints);
    TASK_CHECK(scratch != NULL);
    uint8_t *got = make_index_buffer(W, H, stride);
    Olivec_Quant_Session q = {0};
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, bg, got, stride,
                                  scratch, nints) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, W, H, NULL, NULL) == 0);

    // Swap both storage buffers while keeping every other binding.
    // The new index buffer starts as sentinels; the session must
    // discard propagation state and recompute the whole image.
    int *scratch2 = (int *) malloc(sizeof(int)*nints);
    TASK_CHECK(scratch2 != NULL);
    uint8_t *got2 = make_index_buffer(W, H, stride);
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, bg, got2, stride,
                                  scratch2, nints) == 0);
    int y1, y2;
    TASK_CHECK(olivec_quant_update(&q, 2, 2, 1, 1, &y1, &y2) == 0);
    TASK_CHECK(y1 == 0 && y2 == H - 1); // full rerun
    uint8_t *ref = make_index_buffer(W, H, stride);
    ref_quantize(oc, palette16, 16, bg, ref, stride);
    TASK_CHECK(buffers_match(got2, ref, W, H, stride));
    TASK_CHECK(padding_intact(got2, W, H, stride));

    free(scratch); free(scratch2); free(got); free(got2); free(ref);
    return 0;
}

static int case_empty_and_out_of_bounds_rects(void)
{
    enum { W = 5, H = 5 };
    uint32_t pixels[W*H];
    random_rgba(pixels, W*H, 0x0a0b0c0d);
    Olivec_Canvas oc = olivec_canvas(pixels, W, H, W);

    uint8_t *got = make_index_buffer(W, H, W);
    uint8_t *ref = make_index_buffer(W, H, W);
    int *scratch = (int *) malloc(sizeof(int)*
                                  olivec_quant_scratch_ints(W, H));
    TASK_CHECK(scratch != NULL);
    uint32_t bg = OLIVEC_RGBA(33, 33, 33, 255);
    Olivec_Quant_Session q = {0};
    TASK_CHECK(olivec_quant_begin(&q, oc, palette16, 16, bg, got, W,
                                  scratch,
                                  olivec_quant_scratch_ints(W, H)) == 0);
    TASK_CHECK(olivec_quant_update(&q, 0, 0, W, H, NULL, NULL) == 0);

    uint8_t *snapshot = make_index_buffer(W, H, W);
    memcpy(snapshot, got, (size_t) W*H);

    // Zero-sized rectangles are no-ops.
    int y1 = -9, y2 = -9;
    TASK_CHECK(olivec_quant_update(&q, 1, 1, 0, 2, &y1, &y2) == 0);
    TASK_CHECK(y1 == 1 && y2 == 0);
    TASK_CHECK(olivec_quant_update(&q, 1, 1, 2, 0, &y1, &y2) == 0);
    TASK_CHECK(y1 == 1 && y2 == 0);
    TASK_CHECK(memcmp(got, snapshot, (size_t) W*H) == 0);

    // A rectangle fully outside the canvas is a no-op too.
    TASK_CHECK(olivec_quant_update(&q, W, 0, 3, 2, &y1, &y2) == 0);
    TASK_CHECK(y1 == 1 && y2 == 0);
    TASK_CHECK(olivec_quant_update(&q, -4, -4, 2, 2, &y1, &y2) == 0);
    TASK_CHECK(y1 == 1 && y2 == 0);
    TASK_CHECK(memcmp(got, snapshot, (size_t) W*H) == 0);

    // A rectangle straddling the right/bottom edges gets clamped and
    // still reproduces the full reference.
    for (int y = 3; y < H; ++y) {
        for (int x = 3; x < W; ++x) {
            pixels[y*W + x] = OLIVEC_RGBA(240, 12, 200, 140);
        }
    }
    TASK_CHECK(olivec_quant_update(&q, 3, 3, 10, 10, &y1, &y2) == 0);
    ref_quantize(oc, palette16, 16, bg, ref, W);
    TASK_CHECK(buffers_match(got, ref, W, H, W));
    TASK_CHECK(y1 == 3 && y2 == H - 1);

    free(got); free(ref); free(snapshot); free(scratch);
    return 0;
}

// ------------------------------------------------------------------
// Registration (see task_support/README.md and check.h)
// ------------------------------------------------------------------
const struct task_case task_cases[] = {
    {"full_render", "full_matches_reference", case_full_matches_reference},
    {"full_render", "alpha_compositing", case_alpha_compositing},
    {"full_render", "minimal_palette_equidistant_tie", case_minimal_palette_tie},
    {"full_render", "negative_fixed_point_rounding", case_negative_rounding_rule},

    {"bounded_updates", "interior_dirty_rect", case_interior_update},
    {"bounded_updates", "right_edge_dirty_rect", case_right_edge_update},
    {"bounded_updates", "bottom_edge_dirty_rect", case_bottom_edge_update},
    {"bounded_updates", "propagation_without_index_change",
     case_propagation_without_index_change},
    {"bounded_updates", "invisible_change_reports_no_rows",
     case_invisible_change_stops_early},
    {"bounded_updates", "repeated_updates_stay_correct",
     case_repeated_updates_in_one_session},

    {"compatibility", "invalid_arguments", case_invalid_arguments},
    {"compatibility", "config_changes_force_full_rerun",
     case_config_changes_reset_state},
    {"compatibility", "subcanvas_view_and_index_padding",
     case_subcanvas_and_padding},
    {"compatibility", "storage_swap_forces_full_rerun",
     case_storage_swap_forces_rerun},
    {"compatibility", "empty_and_out_of_bounds_rects",
     case_empty_and_out_of_bounds_rects},
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
