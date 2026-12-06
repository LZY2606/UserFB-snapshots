// Regression tests for the palette quantization session in olive.c.
//
// The suite contains an independent whole-canvas implementation of the
// documented algorithm (see below) and compares the library's output against
// it bit for bit.  The reference shares no arithmetic with olive.c: it stores
// the diffusion error in doubles (every value is integer-valued, so the
// comparison is exact), keeps its own palette/background helpers, and
// re-renders rows from saved per-row boundary vectors.
//
// Cases are registered in the three groups the driver requires: full_render,
// bounded_updates and compatibility.

#include "task_support/check.h"
#define OLIVEC_IMPLEMENTATION
#include "olive.c"

#include <stdlib.h>
#include <string.h>

// ===========================================================================
// Reference implementation of the whole-canvas algorithm
//
// Rules implemented independently from the library:
//   * RGBA pixels are composited over a fixed opaque background using
//     (fg*alpha + bg*(255-alpha))/255 with OLIVEC's channel layout.
//   * The closest palette color minimizes the squared distance over the three
//     8-bit channels; equal distances resolve to the lower palette index.
//   * Errors are signed 1/16 channel units.  The adjusted channel is
//     source*16 + error, saturated to [0, 255*16], then rounded to nearest
//     with exact halves rounded away from zero.
//   * Floyd-Steinberg 7/16, 3/16, 5/16, 1/16 diffusion; even rows scan
//     left-to-right, odd rows right-to-left.  Targets outside the row are
//     dropped.
// ===========================================================================

#define PALETTE_MAX 8
#define CANVAS_MAX 128

typedef struct {
    const uint32_t *pixels; // view origin, canvas stride
    size_t stride;
    int width, height;
    uint32_t palette[PALETTE_MAX];
    size_t palette_count;
    uint32_t background;
    uint8_t indices[CANVAS_MAX*CANVAS_MAX];
    double boundary[CANVAS_MAX*CANVAS_MAX*3]; // error handed to each row
} Reference;

typedef struct { int y1, y2; } Row_Range; // y2 < y1 means empty

static uint32_t ref_channel(uint32_t color, int channel)
{
    return (color >> (8*channel)) & 0xFFu;
}

static int ref_round(double value)
{
    if (value >= 0) return (int)((value + 8.0)/16.0);
    return -(int)((-value + 8.0)/16.0);
}

static void ref_composite(const Reference *ref, uint32_t color, int rgb[3])
{
    for (int c = 0; c < 3; ++c) {
        unsigned fg = ref_channel(color, c);
        unsigned bg = ref_channel(ref->background, c);
        unsigned alpha = ref_channel(color, 3);
        rgb[c] = (int)((fg*alpha + bg*(255u - alpha))/255u);
    }
}

static size_t ref_closest(const Reference *ref, const int rgb[3])
{
    size_t best = 0;
    int best_distance = 0;
    for (size_t i = 0; i < ref->palette_count; ++i) {
        int dr = rgb[0] - (int) ref_channel(ref->palette[i], 0);
        int dg = rgb[1] - (int) ref_channel(ref->palette[i], 1);
        int db = rgb[2] - (int) ref_channel(ref->palette[i], 2);
        int distance = dr*dr + dg*dg + db*db;
        if (i == 0 || distance < best_distance) {
            best = i;
            best_distance = distance;
        }
    }
    return best;
}

// Renders one row.  `incoming` is the error handed down by the row above,
// `row` receives the palette indices, `outgoing` receives the error for the
// row below.
static void ref_row(const Reference *ref, int y, const double *incoming,
                    uint8_t *row, double *outgoing)
{
    int width = ref->width;
    size_t channels = (size_t) width*3;
    int step = (y & 1) ? -1 : 1;
    int start = step > 0 ? 0 : width - 1;
    double *errors = (double *) malloc(channels*sizeof(double));

    memcpy(errors, incoming, channels*sizeof(double));
    memset(outgoing, 0, channels*sizeof(double));

    for (int i = 0; i < width; ++i) {
        int x = start + i*step;
        uint32_t color = ref->pixels[(size_t) y*ref->stride + (size_t) x];
        int rgb[3], target[3];
        double fixed[3];
        size_t index;

        ref_composite(ref, color, rgb);
        for (int c = 0; c < 3; ++c) {
            // Signed fixed point, not clamped: the accumulated error may push
            // the value outside [0, 255*16], and negative values must use the
            // same round-half-away-from-zero rule.
            fixed[c] = (double) rgb[c]*16.0 + errors[(size_t) x*3 + (size_t) c];
            target[c] = ref_round(fixed[c]);
            if (target[c] < 0) target[c] = 0;
            if (target[c] > 255) target[c] = 255;
        }
        index = ref_closest(ref, target);
        row[x] = (uint8_t) index;

        for (int c = 0; c < 3; ++c) {
            // Signed fixed point: the accumulated error may push the value
            // outside [0, 255*16].  Round with the same half-away-from-zero
            // rule, then clamp for palette lookup.  Each Floyd-Steinberg
            // contribution is rounded to a 1/16 unit independently.
            double error = fixed[c] - (double) (int) ref_channel(ref->palette[index], c)*16.0;
            if (x + step >= 0 && x + step < width)
                errors[(size_t) (x + step)*3 + (size_t) c] += ref_round(error*7.0);
            if (x - step >= 0 && x - step < width)
                outgoing[(size_t) (x - step)*3 + (size_t) c] += ref_round(error*3.0);
            outgoing[(size_t) x*3 + (size_t) c] += ref_round(error*5.0);
            if (x + step >= 0 && x + step < width)
                outgoing[(size_t) (x + step)*3 + (size_t) c] += ref_round(error*1.0);
        }
    }
    free(errors);
}

// Re-renders the entire canvas from scratch.  `boundary` receives the error
// handed to every row after the first; the error below the last row is dropped.
static void ref_full(Reference *ref, uint8_t *indices)
{
    int height = ref->height;
    size_t channels = (size_t) ref->width*3;
    double *incoming = (double *) calloc(channels, sizeof(double));
    double *outgoing = (double *) calloc(channels, sizeof(double));

    memset(ref->boundary, 0, (size_t) height*channels*sizeof(double));
    for (int y = 0; y < height; ++y) {
        ref_row(ref, y, incoming, indices + (size_t) y*(size_t) ref->width, outgoing);
        if (y + 1 < height)
            memcpy(ref->boundary + (size_t) (y + 1)*channels, outgoing,
                   channels*sizeof(double));
        {
            double *swap = incoming;
            incoming = outgoing;
            outgoing = swap;
        }
    }
    memcpy(ref->indices, indices, (size_t) ref->width*height);

    free(incoming);
    free(outgoing);
}

// Re-renders rows [first, height) from the saved per-row boundary vectors.
// The propagation stops once `first`/`last_dirty` has been passed and the
// error handed below a row equals the saved boundary of the next row; that is
// the same rule the library uses.  The reference's saved indices and boundary
// vectors are advanced to the new state.  Returns the inclusive range of rows
// whose index changed (y2 < y1 if none).

static Row_Range ref_incremental(Reference *ref, int first, int last_dirty)
{
    int width = ref->width, height = ref->height;
    size_t channels = (size_t) width*3;
    double *incoming = (double *) malloc(channels*sizeof(double));
    double *outgoing = (double *) malloc(channels*sizeof(double));
    uint8_t *previous = (uint8_t *) malloc((size_t) width*height);
    Row_Range range = {0, -1};

    memcpy(previous, ref->indices, (size_t) width*height);
    if (first < 0) first = 0;
    memcpy(incoming, ref->boundary + (size_t) first*channels, channels*sizeof(double));

    for (int y = first; y < height; ++y) {
        int changed = 0;

        ref_row(ref, y, incoming, ref->indices + (size_t) y*width, outgoing);
        for (int x = 0; x < width; ++x) {
            if (previous[(size_t) y*width + (size_t) x] != ref->indices[(size_t) y*width + (size_t) x]) {
                changed = 1;
                break;
            }
        }
        if (changed) {
            if (range.y2 < 0) range.y1 = y;
            range.y2 = y;
        }

        if (y + 1 < height) {
            if (y >= last_dirty &&
                memcmp(outgoing, ref->boundary + (size_t) (y + 1)*channels,
                       channels*sizeof(double)) == 0) {
                break;
            }
            memcpy(ref->boundary + (size_t) (y + 1)*channels, outgoing,
                   channels*sizeof(double));
        }
        memcpy(incoming, outgoing, channels*sizeof(double));
    }

    free(incoming);
    free(outgoing);
    free(previous);
    return range;
}

// ===========================================================================
// Test helpers
// ===========================================================================

#define CHECK(cond) TASK_CHECK(cond)

// For helpers that cannot return an int: report through the shared checker and
// let the caller abort the case via its return value.
static int helper_failed;
#define CHECK_HELPER(cond) do { \
    if (!task_check(!!(cond), #cond, __FILE__, __LINE__)) helper_failed = 1; \
} while (0)

static void ref_init(Reference *ref, const uint32_t *pixels, size_t stride,
                     int width, int height, const uint32_t *palette,
                     size_t palette_count, uint32_t background)
{
    memset(ref, 0, sizeof(*ref));
    ref->pixels = pixels;
    ref->stride = stride;
    ref->width = width;
    ref->height = height;
    ref->palette_count = palette_count;
    ref->background = background;
    memcpy(ref->palette, palette, palette_count*sizeof(uint32_t));
}

// Compares a strided index buffer against the reference's packed one.
static bool indices_match(const uint8_t *indices, size_t stride,
                          const uint8_t *expected, int width, int height)
{
    for (int y = 0; y < height; ++y)
        if (memcmp(indices + (size_t) y*stride, expected + (size_t) y*width, (size_t) width))
            return false;
    return true;
}

// Runs a library full render and brings the reference to the same state.
// Returns NULL when an assertion already failed.
static Olivec_Quantizer *library_full(Olivec_Canvas canvas, const uint32_t *palette,
                                      size_t palette_count, uint32_t background,
                                      uint8_t *indices, size_t stride,
                                      Reference *ref)
{
    Olivec_Quant_Config config = {background, palette, palette_count};
    Olivec_Quantizer *q = olivec_quantizer_create(&config);
    uint8_t *expected = (uint8_t *) malloc((size_t) ref->width*(size_t) ref->height);

    helper_failed = 0;
    if (q == NULL) {
        CHECK_HELPER(q != NULL);
        free(expected);
        return NULL;
    }
    CHECK_HELPER(olivec_quantizer_update_full(q, canvas, indices, stride).y2 == ref->height - 1);
    ref_full(ref, expected);
    CHECK_HELPER(indices_match(indices, stride, expected, ref->width, ref->height));
    free(expected);
    if (helper_failed) {
        olivec_quantizer_destroy(q);
        return NULL;
    }
    return q;
}

// Applies one library update and checks it against the reference mirror:
// identical indices, and a reported row range identical to the range the
// reference observed.  The reference is advanced by the same update (using
// the same stopping rule) so both sides keep the same saved boundary state.
// `first_dirty`/`last_dirty` are the clipped inclusive rows of the dirty
// rectangle.  Returns 0 when the comparison succeeded.
static int update_and_compare(Olivec_Quantizer *q, Olivec_Canvas canvas,
                              Reference *ref, uint8_t *indices, size_t stride,
                              Olivec_Quant_Rect dirty, int first_dirty, int last_dirty)
{
    Reference snapshot;
    uint8_t *expected = (uint8_t *) malloc((size_t) ref->width*(size_t) ref->height);
    Olivec_Quant_Range got;
    Row_Range want;
    int failed = 0;

    snapshot = *ref; // pre-update state for the full re-render comparison
    got = olivec_quantizer_update(q, canvas, indices, stride, dirty);
    want = ref_incremental(ref, first_dirty, last_dirty);

    ref_full(&snapshot, expected);
    if (memcmp(indices, expected, (size_t) ref->width*(size_t) ref->height) != 0) failed = 1;
    if (got.y1 != want.y1 || got.y2 != want.y2) failed = 1;

    CHECK(!failed);
    free(expected);
    return failed;
}

// ===========================================================================
// Group: full_render
// ===========================================================================

static int full_opaque_gradient(void)
{
    enum { W = 21, H = 16 };
    uint32_t pixels[W*H];
    uint32_t palette[4] = {0xFF000000u, 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF101010u;
    for (int y = 4; y < 11; ++y)
        for (int x = 5; x < 15; ++x)
            pixels[y*W + x] = 0xFF000000u | (0x10u*(uint32_t) x) |
                              (0x08u*(uint32_t) y << 8) | (0x40u << 16);

    ref_init(&ref, pixels, W, W, H, palette, 4, 0xFF101010u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 4, 0xFF101010u, indices, W, &ref);
        CHECK(q != NULL);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// Semi-transparent pixels must be composited onto the fixed background before
// palette lookup; fully transparent pixels show the background.
static int full_alpha_composite(void)
{
    enum { W = 12, H = 9 };
    uint32_t pixels[W*H];
    uint32_t palette[3] = {0xFF000000u, 0xFFFF2020u, 0xFF2040FFu};
    uint8_t indices[W*H];
    Reference ref;

    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            pixels[y*W + x] = 0x11223344u;
            if ((x + y) % 3 == 0) pixels[y*W + x] = 0x00ABCDEFu; // transparent
            if ((x + y) % 3 == 1) pixels[y*W + x] = 0x80FF8040u; // half alpha
        }
    }

    ref_init(&ref, pixels, W, W, H, palette, 3, 0xFF404040u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 3, 0xFF404040u, indices, W, &ref);
        CHECK(q != NULL);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// A one-color palette must always produce index 0, even while the accumulated
// error saturates.
static int full_minimal_palette(void)
{
    enum { W = 31, H = 7 };
    uint32_t pixels[W*H];
    uint32_t palette[1] = {0xFF336699u};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF000000u | ((uint32_t) i*37u & 0xFFFFFFu);

    ref_init(&ref, pixels, W, W, H, palette, 1, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 1, 0xFF000000u, indices, W, &ref);
        CHECK(q != NULL);
        for (int i = 0; i < W*H; ++i) CHECK(indices[i] == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// Two palette entries at the same squared distance must resolve to the lower
// index.
static int full_tie_lowest_index(void)
{
    enum { W = 5, H = 3 };
    uint32_t pixels[W*H];
    uint32_t palette[3] = {0xFF000000u, 0xFF800000u, 0xFF800000u};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF800000u;

    ref_init(&ref, pixels, W, W, H, palette, 3, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 3, 0xFF000000u, indices, W, &ref);
        CHECK(q != NULL);
        // Index 1 has zero distance here and index 2 also does; the lower wins.
        CHECK(indices[0] == 1);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// A subcanvas view with its own stride: the result must be identical to
// running the whole algorithm on the view, and padding outside the view (other
// columns, rows above/below, stride gaps) must not change.
static int full_subcanvas_view(void)
{
    enum { W = 14, H = 10, PAD = 3 };
    size_t stride = W + PAD;
    uint32_t pixels[(H + PAD + 2)*(W + PAD)];
    uint32_t snapshot[(H + PAD + 2)*(W + PAD)];
    uint32_t palette[4] = {0xFF000000u, 0xFFFF00FFu, 0xFF00FFFFu, 0xFFFFFF00u};
    int sw = 8, sh = 6;
    uint8_t indices[8*6];
    Reference ref;

    memset(pixels, 0x77, sizeof(pixels));
    for (size_t y = 0; y < H + PAD; ++y)
        for (size_t x = 0; x < W; ++x)
            pixels[y*stride + x] = 0xFF000000u | ((uint32_t) (x*13 + y*29) & 0xFFFFFFu);
    memcpy(snapshot, pixels, sizeof(pixels));

    ref_init(&ref, pixels + 2*stride + 3, stride, sw, sh, palette, 4, 0xFF202020u);
    {
        Olivec_Canvas root = olivec_canvas(pixels, W, H + PAD, stride);
        Olivec_Canvas view = olivec_subcanvas(root, 3, 2, sw, sh);
        Olivec_Quantizer *q = olivec_quantizer_create(&(Olivec_Quant_Config){
            0xFF202020u, palette, 4});
        uint8_t expected[8*6];
        Olivec_Quant_Range range;

        CHECK(q != NULL);
        CHECK(view.width == (size_t) sw && view.height == (size_t) sh && view.stride == stride);
        range = olivec_quantizer_update(q, view, indices, (size_t) sw, (Olivec_Quant_Rect){0});
        CHECK(range.y1 == 0 && range.y2 == sh - 1);
        ref_full(&ref, expected);
        CHECK(memcmp(indices, expected, sizeof(indices)) == 0);

        // The quantizer only reads the canvas: nothing, not even the view's
        // own pixels or any padding slot, may change.
        CHECK(memcmp(pixels, snapshot, sizeof(pixels)) == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// Index rows must honor a stride larger than the width and leave padding bytes
// alone.
static int full_index_stride_padding(void)
{
    enum { W = 9, H = 6, PAD = 4 };
    size_t stride = W + PAD;
    uint32_t pixels[W*H];
    uint32_t palette[3] = {0xFF000000u, 0xFF00FF00u, 0xFF0000FFu};
    uint8_t indices[H*(W + PAD)];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF000000u | ((uint32_t) i*31u & 0xFFFFFFu);
    memset(indices, 0xA5, sizeof(indices));

    ref_init(&ref, pixels, W, W, H, palette, 3, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 3, 0xFF000000u, indices, stride, &ref);
        CHECK(q != NULL);
        for (int y = 0; y < H; ++y)
            for (size_t x = W; x < stride; ++x)
                CHECK(indices[(size_t) y*stride + x] == 0xA5);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// ===========================================================================
// Group: bounded_updates
// ===========================================================================

// A small square moving one pixel down and right: only rows that actually
// change are reported, and the result equals a fresh full render.
static int update_moving_square(void)
{
    enum { W = 24, H = 20 };
    uint32_t pixels[W*H];
    uint32_t palette[6] = {0xFF000000u, 0xFFC00000u, 0xFF00C000u, 0xFF0000C0u,
                           0xFFC0C000u, 0xFF808080u};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF101010u;
    ref_init(&ref, pixels, W, W, H, palette, 6, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 6, 0xFF000000u, indices, W, &ref);
        int dirty_x = 10, dirty_y = 9, dirty_w = 4, dirty_h = 3;
        CHECK(q != NULL);

        for (int y = dirty_y; y < dirty_y + dirty_h; ++y)
            for (int x = dirty_x; x < dirty_x + dirty_w; ++x)
                pixels[y*W + x] = 0xFFC00000u;
        CHECK(update_and_compare(q, canvas, &ref, indices, W,
            (Olivec_Quant_Rect){dirty_x, dirty_y, dirty_w, dirty_h},
            dirty_y, dirty_y + dirty_h - 1) == 0);

        for (int y = dirty_y; y < dirty_y + dirty_h; ++y)
            for (int x = dirty_x; x < dirty_x + dirty_w; ++x)
                pixels[y*W + x] = 0xFF101010u;
        for (int y = dirty_y + 1; y < dirty_y + dirty_h + 1; ++y)
            for (int x = dirty_x + 1; x < dirty_x + dirty_w + 1; ++x)
                pixels[y*W + x] = 0xFFC00000u;
        CHECK(update_and_compare(q, canvas, &ref, indices, W,
            (Olivec_Quant_Rect){dirty_x, dirty_y, dirty_w + 1, dirty_h + 1},
            dirty_y, dirty_y + dirty_h) == 0);

        olivec_quantizer_destroy(q);
    }
    return 0;
}

// Changing the rightmost pixel of the image: errors must be dropped at the
// right boundary on even rows and the left boundary on odd rows.
static int update_right_edge(void)
{
    enum { W = 18, H = 12 };
    uint32_t pixels[W*H];
    uint32_t palette[4] = {0xFF000000u, 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF202020u;
    ref_init(&ref, pixels, W, W, H, palette, 4, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 4, 0xFF000000u, indices, W, &ref);
        CHECK(q != NULL);

        pixels[3*W + (W - 1)] = 0xFF00FF00u;
        CHECK(update_and_compare(q, canvas, &ref, indices, W,
            (Olivec_Quant_Rect){W - 1, 3, 1, 1}, 3, 3) == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// Changing a pixel on the bottom row: diffusion below the canvas is dropped
// and the reported range never leaves the canvas.
static int update_bottom_edge(void)
{
    enum { W = 16, H = 9 };
    uint32_t pixels[W*H];
    uint32_t palette[5] = {0xFF000000u, 0xFF00FFFFu, 0xFFFF00FFu, 0xFFFFFF00u, 0xFF404040u};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF303030u;
    ref_init(&ref, pixels, W, W, H, palette, 5, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 5, 0xFF000000u, indices, W, &ref);
        CHECK(q != NULL);

        pixels[(H - 1)*W + 6] = 0xFF00FFFFu;
        CHECK(update_and_compare(q, canvas, &ref, indices, W,
            (Olivec_Quant_Rect){6, H - 1, 1, 1}, H - 1, H - 1) == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// A pixel whose nearest palette index does not change but whose quantization
// error does: rows below must still be re-diffused exactly like a full render.
static int update_same_index_new_error(void)
{
    enum { W = 14, H = 13 };
    uint32_t pixels[W*H];
    uint32_t palette[2] = {0xFF000000u, 0xFF101010u};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF808080u;
    ref_init(&ref, pixels, W, W, H, palette, 2, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 2, 0xFF000000u, indices, W, &ref);
        CHECK(q != NULL);

        // 0x70 and 0x80 both choose index 1 here, with different errors.
        CHECK(indices[2*W + 5] == 1);
        pixels[2*W + 5] = 0xFF707070u;
        CHECK(update_and_compare(q, canvas, &ref, indices, W,
            (Olivec_Quant_Rect){5, 2, 1, 1}, 2, 2) == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// A change near the top must stop propagating once the saved boundary error is
// reached instead of re-rendering to the bottom; the reported range and the
// output must still match a full render.
static int update_propagation_stops(void)
{
    enum { W = 10, H = 40 };
    uint32_t pixels[W*H];
    uint32_t palette[2] = {0xFF000000u, 0xFFFFFFFFu};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF000000u;
    ref_init(&ref, pixels, W, W, H, palette, 2, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 2, 0xFF000000u, indices, W, &ref);
        CHECK(q != NULL);

        pixels[1*W + 3] = 0xFFFFFFFFu;
        CHECK(update_and_compare(q, canvas, &ref, indices, W,
            (Olivec_Quant_Rect){3, 1, 1, 1}, 1, 1) == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// Changing a pixel must leave rows above the first dirty row untouched.
static int update_rows_above_untouched(void)
{
    enum { W = 15, H = 18 };
    uint32_t pixels[W*H];
    uint32_t palette[4] = {0xFF000000u, 0xFFAA0000u, 0xFF00AA00u, 0xFF0000AAu};
    uint8_t indices[W*H];
    uint8_t before[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF000000u | ((uint32_t) i*17u & 0xFFFFFFu);
    ref_init(&ref, pixels, W, W, H, palette, 4, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 4, 0xFF000000u, indices, W, &ref);
        CHECK(q != NULL);
        memcpy(before, indices, sizeof(before));

        pixels[9*W + 7] = 0xFFAA0000u;
        CHECK(update_and_compare(q, canvas, &ref, indices, W,
            (Olivec_Quant_Rect){7, 9, 2, 2}, 9, 10) == 0);
        CHECK(memcmp(before, indices, (size_t) W*9) == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// Several successive updates, including right and bottom edges, always agree
// with a full render and with the reference mirror.
static int update_repeated(void)
{
    enum { W = 20, H = 15 };
    uint32_t pixels[W*H];
    uint32_t palette[5] = {0xFF000000u, 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFF808080u};
    uint8_t indices[W*H];
    Reference ref;
    static const struct { int x, y, w, h; uint32_t color; } edits[] = {
        {2, 1, 3, 2, 0xFFFF0000u},
        {W - 2, 4, 2, 1, 0xFF00FF00u},
        {5, 7, 1, 1, 0xFF0000FFu},
        {W - 4, H - 2, 3, 2, 0xFFFF8000u},
        {0, 3, 1, 1, 0xFF808080u},
    };

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF202020u;
    ref_init(&ref, pixels, W, W, H, palette, 5, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 5, 0xFF000000u, indices, W, &ref);
        CHECK(q != NULL);

        for (int step = 0; step < (int)(sizeof(edits)/sizeof(edits[0])); ++step) {
            for (int y = edits[step].y; y < edits[step].y + edits[step].h; ++y)
                for (int x = edits[step].x; x < edits[step].x + edits[step].w; ++x)
                    pixels[y*W + x] = edits[step].color;
            CHECK(update_and_compare(q, canvas, &ref, indices, W,
                (Olivec_Quant_Rect){edits[step].x, edits[step].y,
                                    edits[step].w, edits[step].h},
                edits[step].y, edits[step].y + edits[step].h - 1) == 0);
        }
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// A wider-than-tall dirty rectangle whose error outlives the dirty rows: the
// library must propagate below the last dirty row until the saved boundary is
// reproduced.
static int update_error_outlives_dirty_rows(void)
{
    enum { W = 12, H = 22 };
    uint32_t pixels[W*H];
    uint32_t palette[3] = {0xFF000000u, 0xFF7F7F7Fu, 0xFFFFFFFFu};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF000000u;
    ref_init(&ref, pixels, W, W, H, palette, 3, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 3, 0xFF000000u, indices, W, &ref);
        CHECK(q != NULL);

        pixels[5*W + 6] = 0xFFFFFFFFu;
        CHECK(update_and_compare(q, canvas, &ref, indices, W,
            (Olivec_Quant_Rect){6, 5, 2, 2}, 5, 6) == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// ===========================================================================
// Group: compatibility
// ===========================================================================

// Out-of-bounds, empty and no-change dirty rectangles must be handled like
// olivec_normalize_rect; an update without changes reports an empty range and
// leaves the output alone.  Negative sizes run right-to-left/bottom-to-top.
static int compat_dirty_clipping(void)
{
    enum { W = 13, H = 11 };
    uint32_t pixels[W*H];
    uint32_t palette[3] = {0xFF000000u, 0xFF00A000u, 0xFF0000A0u};
    uint8_t indices[W*H];
    uint8_t before[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF404040u;
    ref_init(&ref, pixels, W, W, H, palette, 3, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 3, 0xFF000000u, indices, W, &ref);
        Olivec_Quant_Range range;
        CHECK(q != NULL);

        range = olivec_quantizer_update(q, canvas, indices, W, (Olivec_Quant_Rect){W + 5, 2, 3, 4});
        CHECK(range.y2 < range.y1);
        range = olivec_quantizer_update(q, canvas, indices, W, (Olivec_Quant_Rect){2, 2, 0, 3});
        CHECK(range.y2 < range.y1);
        memcpy(before, indices, sizeof(before));
        range = olivec_quantizer_update(q, canvas, indices, W, (Olivec_Quant_Rect){1, 1, 4, 4});
        CHECK(range.y2 < range.y1);
        CHECK(memcmp(before, indices, sizeof(before)) == 0);

        // Negative width and height: the rectangle runs right-to-left and
        // bottom-to-top, covering x=5..7 and y=5..6 after normalization.
        pixels[5*W + 5] = 0xFF00A000u;
        pixels[5*W + 7] = 0xFF00A000u;
        CHECK(update_and_compare(q, canvas, &ref, indices, W,
            (Olivec_Quant_Rect){7, 6, -3, -2}, 5, 6) == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// A palette or background change discards the saved propagation state: even a
// tiny dirty rectangle triggers a full recompute.
static int compat_palette_and_background(void)
{
    enum { W = 12, H = 10 };
    uint32_t pixels[W*H];
    uint32_t palette[3] = {0xFF000000u, 0xFF00FF00u, 0xFF0000FFu};
    uint32_t new_palette[3] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu};
    uint8_t indices[W*H];
    Reference ref;
    Reference snapshot;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF808080u;
    ref_init(&ref, pixels, W, W, H, palette, 3, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 3, 0xFF000000u, indices, W, &ref);
        uint8_t expected[W*H];
        Olivec_Quant_Range range;
        CHECK(q != NULL);

        CHECK(olivec_quantizer_set_palette(q, new_palette, 3));
        ref.palette[0] = new_palette[0];
        snapshot = ref;
        ref_full(&snapshot, expected);
        range = olivec_quantizer_update(q, canvas, indices, W, (Olivec_Quant_Rect){2, 2, 1, 1});
        CHECK(range.y1 == 0 && range.y2 == H - 1);
        CHECK(memcmp(indices, expected, sizeof(indices)) == 0);
        ref_full(&ref, expected); // bring the mirror in sync

        CHECK(olivec_quantizer_set_background(q, 0xFF808080u));
        ref.background = 0xFF808080u;
        snapshot = ref;
        ref_full(&snapshot, expected);
        range = olivec_quantizer_update(q, canvas, indices, W, (Olivec_Quant_Rect){0, 0, 0, 0});
        CHECK(range.y1 == 0 && range.y2 == H - 1);
        CHECK(memcmp(indices, expected, sizeof(indices)) == 0);
        ref_full(&ref, expected);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// Changing the canvas geometry between updates also forces a full render and
// must not read stale dimensions.
static int compat_size_change(void)
{
    uint32_t big[16*12];
    uint32_t small[9*7];
    uint32_t palette[3] = {0xFF000000u, 0xFFFF8000u, 0xFF0080FFu};
    uint8_t indices[16*12];

    for (int i = 0; i < 16*12; ++i) big[i] = 0xFF000000u | ((uint32_t) i*41u & 0xFFFFFFu);
    for (int i = 0; i < 9*7; ++i) small[i] = 0xFF000000u | ((uint32_t) i*29u & 0xFFFFFFu);

    {
        Olivec_Quant_Config config = {0xFF202020u, palette, 3};
        Olivec_Quantizer *q = olivec_quantizer_create(&config);
        Olivec_Canvas first = olivec_canvas(big, 16, 12, 16);
        Olivec_Canvas second = olivec_canvas(small, 9, 7, 9);
        Olivec_Quant_Range range;
        Reference ref;
        uint8_t expected[9*7];

        CHECK(q != NULL);
        range = olivec_quantizer_update(q, first, indices, 16, (Olivec_Quant_Rect){0});
        CHECK(range.y1 == 0 && range.y2 == 11);

        ref_init(&ref, small, 9, 9, 7, palette, 3, 0xFF202020u);
        ref_full(&ref, expected);
        range = olivec_quantizer_update(q, second, indices, 9, (Olivec_Quant_Rect){0, 0, 0, 0});
        CHECK(range.y1 == 0 && range.y2 == 6);
        CHECK(memcmp(indices, expected, sizeof(expected)) == 0);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// olivec_quantizer_invalidate() forces the next update to be a full render.
static int compat_invalidate(void)
{
    enum { W = 11, H = 8 };
    uint32_t pixels[W*H];
    uint32_t palette[3] = {0xFF000000u, 0xFFCC0000u, 0xFF0000CCu};
    uint8_t indices[W*H];
    Reference ref;

    for (int i = 0; i < W*H; ++i) pixels[i] = 0xFF808080u;
    ref_init(&ref, pixels, W, W, H, palette, 3, 0xFF000000u);
    {
        Olivec_Canvas canvas = olivec_canvas(pixels, W, H, W);
        Olivec_Quantizer *q = library_full(canvas, palette, 3, 0xFF000000u, indices, W, &ref);
        Olivec_Quant_Range range;
        CHECK(q != NULL);

        olivec_quantizer_invalidate(q);
        range = olivec_quantizer_update(q, canvas, indices, W, (Olivec_Quant_Rect){4, 4, 1, 1});
        CHECK(range.y1 == 0 && range.y2 == H - 1);
        olivec_quantizer_destroy(q);
    }
    return 0;
}

// ===========================================================================
// Registration
// ===========================================================================

const struct task_case task_cases[] = {
    {"full_render", "opaque_gradient", full_opaque_gradient},
    {"full_render", "alpha_composite", full_alpha_composite},
    {"full_render", "minimal_palette", full_minimal_palette},
    {"full_render", "tie_lowest_index", full_tie_lowest_index},
    {"full_render", "subcanvas_view", full_subcanvas_view},
    {"full_render", "index_stride_padding", full_index_stride_padding},

    {"bounded_updates", "moving_square", update_moving_square},
    {"bounded_updates", "right_edge", update_right_edge},
    {"bounded_updates", "bottom_edge", update_bottom_edge},
    {"bounded_updates", "same_index_new_error", update_same_index_new_error},
    {"bounded_updates", "propagation_stops", update_propagation_stops},
    {"bounded_updates", "rows_above_untouched", update_rows_above_untouched},
    {"bounded_updates", "repeated", update_repeated},
    {"bounded_updates", "error_outlives_dirty_rows", update_error_outlives_dirty_rows},

    {"compatibility", "dirty_clipping", compat_dirty_clipping},
    {"compatibility", "palette_and_background", compat_palette_and_background},
    {"compatibility", "size_change", compat_size_change},
    {"compatibility", "invalidate", compat_invalidate},
};

const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
