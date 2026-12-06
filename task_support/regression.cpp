// Tests for agg::render_lcd_text().
//
// Registered groups (see task_support/run.sh):
//   lcdOrder    - RGB/BGR band order, edge and interior pixels
//   lcdTile     - tiled redraw must match a full-width render
//   lcdFallback - transparent / rotated / sheared fallbacks
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "check.h"
#include "agg_basics.h"
#include "agg_color_rgba.h"
#include "agg_gamma_functions.h"
#include "agg_lcd_text.h"
#include "agg_path_storage.h"
#include "agg_trans_affine.h"

namespace
{
    const int W = 10;
    const int H = 8;

    agg::path_storage asymmetric_slanted_path()
    {
        // A closed triangle whose left edge is a non-vertical slant, and
        // whose top/bottom corners are deliberately off the pixel grid.
        // The slant makes the subpixel coverage of the three LCD bands
        // differ from each other; a pixel on the leading edge therefore
        // has distinct R, G and B values.
        agg::path_storage path;
        path.move_to(1.25, 1.0);
        path.line_to(6.0, 3.5);
        path.line_to(1.25, 7.0);
        path.close_polygon();
        return path;
    }

    agg::path_storage axis_aligned_path()
    {
        // Left edge exactly on a device-pixel boundary: only the trailing
        // (right) edge is anti-aliased, giving a known coverage profile.
        agg::path_storage path;
        path.move_to(4.0, 0.0);
        path.line_to(8.0, 0.0);
        path.line_to(8.0, 4.0);
        path.line_to(4.0, 4.0);
        path.close_polygon();
        return path;
    }

    std::vector<unsigned char> blank_buffer()
    {
        return std::vector<unsigned char>(W * H * 3, 0);
    }

    const unsigned char* pixel(const std::vector<unsigned char>& buffer,
                               int x, int y)
    {
        return &buffer[std::size_t(y * W + x) * 3];
    }

    inline bool byte_is(const unsigned char* p, int r, int g, int b)
    {
        return p[0] == r && p[1] == g && p[2] == b;
    }

    inline bool rgb_strictly_increasing(const unsigned char* p)
    {
        return p[0] < p[1] && p[1] < p[2];
    }

    inline bool rgb_strictly_decreasing(const unsigned char* p)
    {
        return p[0] > p[1] && p[1] > p[2];
    }

    inline bool rgb_equal(const unsigned char* p)
    {
        return p[0] == p[1] && p[1] == p[2];
    }

    // Count pixels whose color channels are visibly ordered one way or the
    // other; used to ensure the asymmetric path really exercises the strips.
    int count_ordered(const std::vector<unsigned char>& buffer, bool increasing)
    {
        int n = 0;
        for (int y = 0; y < H; ++y)
        {
            for (int x = 0; x < W; ++x)
            {
                const unsigned char* p = pixel(buffer, x, y);
                if (increasing ? rgb_strictly_increasing(p)
                               : rgb_strictly_decreasing(p))
                {
                    ++n;
                }
            }
        }
        return n;
    }

    agg::rgba8 white()
    {
        return agg::rgba8(255, 255, 255);
    }
}

//------------------------------------------------------------------------
// lcdOrder
//------------------------------------------------------------------------
static int lcd_order_basic()
{
    agg::path_storage path = asymmetric_slanted_path();
    agg::trans_affine identity;
    std::vector<unsigned char> rgb = blank_buffer();
    std::vector<unsigned char> bgr = blank_buffer();

    TASK_CHECK(agg::render_lcd_text(path, identity, rgb.data(), W, H, 3 * W,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::lcd);
    TASK_CHECK(agg::render_lcd_text(path, identity, bgr.data(), W, H, 3 * W,
                                    0, 0, W, H, true, true, white()) ==
               agg::LcdTextResult::lcd);

    // The untransformed geometry has no opaque interior pixel, but the
    // filtered coverage leaves room for ordered colors on the slant.
    TASK_CHECK(count_ordered(rgb, true) > 0);
    TASK_CHECK(count_ordered(rgb, false) > 0);

    // Every pixel is identical under channel reorder; BGR swaps the edge
    // strips, which shows up as the reversed triple.
    for (int y = 0; y < H; ++y)
    {
        for (int x = 0; x < W; ++x)
        {
            const unsigned char* p = pixel(rgb, x, y);
            const unsigned char* q = pixel(bgr, x, y);
            TASK_CHECK(p[0] == q[2]);
            TASK_CHECK(p[1] == q[1]);
            TASK_CHECK(p[2] == q[0]);
        }
    }
    return 0;
}

static int lcd_order_edge_profile()
{
    // Axis-aligned left edge: the leading device pixel receives a
    // decreasing coverage profile from the [1 2 3 2 1]/9 diffusion.
    agg::path_storage path = axis_aligned_path();
    agg::trans_affine identity;
    std::vector<unsigned char> rgb = blank_buffer();
    std::vector<unsigned char> bgr = blank_buffer();

    TASK_CHECK(agg::render_lcd_text(path, identity, rgb.data(), W, H, 3 * W,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::lcd);
    TASK_CHECK(agg::render_lcd_text(path, identity, bgr.data(), W, H, 3 * W,
                                    0, 0, W, H, true, true, white()) ==
               agg::LcdTextResult::lcd);

    // Solid interior.
    const unsigned char* inside = pixel(rgb, 6, 1);
    TASK_CHECK(byte_is(inside, 255, 255, 255));

    // First partly covered pixel at x = 3.  The leftmost strip is shaded
    // more than the middle, which is shaded more than the right strip.
    const unsigned char* edge = pixel(rgb, 3, 1);
    TASK_CHECK(edge[0] < edge[1]);
    TASK_CHECK(edge[1] < edge[2]);
    TASK_CHECK(edge[2] < 255);

    // Fully outside.
    TASK_CHECK(byte_is(pixel(rgb, 2, 1), 0, 0, 0));
    TASK_CHECK(byte_is(pixel(rgb, 0, 0), 0, 0, 0));

    // BGR is the exact strip-order mirror of RGB.
    const unsigned char* edge_bgr = pixel(bgr, 3, 1);
    TASK_CHECK(edge_bgr[0] == edge[2]);
    TASK_CHECK(edge_bgr[1] == edge[1]);
    TASK_CHECK(edge_bgr[2] == edge[0]);

    // Strip filtering also diffuses into the last pixel of the shape; the
    // trailing edge loses coverage towards the right, so the order is
    // reversed there.
    const unsigned char* trailing = pixel(rgb, 7, 1);
    TASK_CHECK(trailing[0] > trailing[1]);
    TASK_CHECK(trailing[1] > trailing[2]);
    TASK_CHECK(trailing[2] > 0);
    return 0;
}

static int lcd_order_alpha_linear()
{
    // Half-transparent white over a mid-gray surface.  The result must be
    // the sRGB-decoded linear blend, not a naive byte average.
    agg::path_storage path = axis_aligned_path();
    agg::trans_affine identity;
    const int bg = 64;
    std::vector<unsigned char> buffer(std::size_t(W) * H * 3,
                                      static_cast<unsigned char>(bg));    agg::rgba8 half(255, 255, 255, 128);

    TASK_CHECK(agg::render_lcd_text(path, identity, buffer.data(), W, H, 3 * W,
                                    0, 0, W, H, false, true, half) ==
               agg::LcdTextResult::lcd);

    const unsigned char* inside = pixel(buffer, 6, 1);
    TASK_CHECK(rgb_equal(inside));

    double alpha = 128.0 / 255.0;
    double bg_linear = agg::sRGB_to_linear(double(bg) / 255.0);
    double expected_linear = 1.0 * alpha + bg_linear * (1.0 - alpha);
    int expected = int(agg::linear_to_sRGB(expected_linear) * 255.0 + 0.5);
    int naive = (bg + 255) / 2;
    TASK_CHECK(inside[0] == expected);
    TASK_CHECK(expected != naive);
    return 0;
}

//------------------------------------------------------------------------
// lcdTile
//------------------------------------------------------------------------
static int lcd_tile_split_two()
{
    agg::path_storage path = asymmetric_slanted_path();
    agg::trans_affine identity;
    std::vector<unsigned char> full = blank_buffer();
    std::vector<unsigned char> tiles = blank_buffer();

    TASK_CHECK(agg::render_lcd_text(path, identity, full.data(), W, H, 3 * W,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::lcd);
    TASK_CHECK(agg::render_lcd_text(path, identity, tiles.data(), W, H, 3 * W,
                                    0, 0, 4, H, false, true, white()) ==
               agg::LcdTextResult::lcd);
    TASK_CHECK(agg::render_lcd_text(path, identity, tiles.data(), W, H, 3 * W,
                                    4, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::lcd);

    TASK_CHECK(std::memcmp(full.data(), tiles.data(), full.size()) == 0);
    return 0;
}

static int lcd_tile_split_many()
{
    agg::path_storage path = asymmetric_slanted_path();
    agg::trans_affine identity;
    std::vector<unsigned char> full = blank_buffer();
    std::vector<unsigned char> tiles = blank_buffer();

    TASK_CHECK(agg::render_lcd_text(path, identity, full.data(), W, H, 3 * W,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::lcd);
    // Cut every column separately; junctions land inside partly covered
    // anti-aliased pixels and inside the filter support.
    for (int x = 0; x < W; ++x)
    {
        TASK_CHECK(agg::render_lcd_text(path, identity, tiles.data(), W, H, 3 * W,
                                        x, 0, x + 1, H, false, true, white()) ==
                   agg::LcdTextResult::lcd);
    }
    TASK_CHECK(std::memcmp(full.data(), tiles.data(), full.size()) == 0);
    return 0;
}

static int lcd_tile_subrects_and_stride()
{
    agg::path_storage path = asymmetric_slanted_path();
    agg::trans_affine identity;
    std::vector<unsigned char> full = blank_buffer();
    TASK_CHECK(agg::render_lcd_text(path, identity, full.data(), W, H, 3 * W,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::lcd);

    // Padded stride, 4x4 tiles, and a tile clipped by the surface edge.
    const int stride = 3 * W + 5;
    std::vector<unsigned char> padded(std::size_t(stride) * H, 0);
    TASK_CHECK(agg::render_lcd_text(path, identity, padded.data(), W, H, stride,
                                    0, 0, 3, 3, false, true, white()) ==
               agg::LcdTextResult::lcd);
    TASK_CHECK(agg::render_lcd_text(path, identity, padded.data(), W, H, stride,
                                    3, 0, 6, 3, false, true, white()) ==
               agg::LcdTextResult::lcd);
    TASK_CHECK(agg::render_lcd_text(path, identity, padded.data(), W, H, stride,
                                    6, 0, W, 3, false, true, white()) ==
               agg::LcdTextResult::lcd);
    TASK_CHECK(agg::render_lcd_text(path, identity, padded.data(), W, H, stride,
                                    0, 3, 5, H + 2, false, true, white()) ==
               agg::LcdTextResult::lcd);
    TASK_CHECK(agg::render_lcd_text(path, identity, padded.data(), W, H, stride,
                                    5, 3, W + 3, H, false, true, white()) ==
               agg::LcdTextResult::lcd);

    // Padding bytes stay untouched and visible rows match the full render.
    for (int y = 0; y < H; ++y)
    {
        TASK_CHECK(std::memcmp(padded.data() + std::size_t(y) * stride,
                               full.data() + std::size_t(y) * 3 * W, 3 * W) == 0);
        for (int k = 0; k < 5; ++k)
        {
            TASK_CHECK(padded[std::size_t(y) * stride + 3 * W + k] == 0);
        }
    }
    return 0;
}

//------------------------------------------------------------------------
// lcdFallback
//------------------------------------------------------------------------
static int lcd_fallback_transparent()
{
    agg::path_storage path = asymmetric_slanted_path();
    agg::trans_affine identity;
    std::vector<unsigned char> buffer(W * H * 3, 37);

    TASK_CHECK(agg::render_lcd_text(path, identity, buffer.data(), W, H, 3 * W,
                                    0, 0, W, H, false, false, white()) ==
               agg::LcdTextResult::gray);

    // opaque == false must not write the RGB surface at all.
    for (std::size_t i = 0; i < buffer.size(); ++i)
    {
        TASK_CHECK(buffer[i] == 37);
    }
    return 0;
}

static int lcd_fallback_skew()
{
    agg::path_storage path = asymmetric_slanted_path();
    agg::trans_affine skew(1.0, 0.06, 0.03, 1.0, 0.0, 0.0);
    std::vector<unsigned char> gray = blank_buffer();

    TASK_CHECK(agg::render_lcd_text(path, skew, gray.data(), W, H, 3 * W,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::gray);

    // Grayscale output: all three channels equal on every painted pixel.
    int painted = 0;
    for (int y = 0; y < H; ++y)
    {
        for (int x = 0; x < W; ++x)
        {
            const unsigned char* p = pixel(gray, x, y);
            TASK_CHECK(p[0] == p[1]);
            TASK_CHECK(p[1] == p[2]);
            if (p[0]) ++painted;
        }
    }
    TASK_CHECK(painted > 0);
    return 0;
}

static int lcd_fallback_rotate_and_clip()
{
    agg::path_storage path = asymmetric_slanted_path();
    agg::trans_affine rotation;
    rotation.rotate(0.2);
    rotation.translate(1.0, 0.0);

    std::vector<unsigned char> buffer(W * H * 3, 37);
    TASK_CHECK(agg::render_lcd_text(path, rotation, buffer.data(), W, H, 3 * W,
                                    0, 0, 4, H, false, true, white()) ==
               agg::LcdTextResult::gray);

    // Old grayscale path must respect the requested rectangle: pixels right
    // of x1 are untouched.
    for (int y = 0; y < H; ++y)
    {
        for (int x = 4; x < W; ++x)
        {
            for (int c = 0; c < 3; ++c)
            {
                TASK_CHECK(buffer[std::size_t(y * W + x) * 3 + c] == 37);
            }
        }
    }
    // Something was drawn inside the rectangle, and it is gray.
    int painted = 0;
    for (int y = 0; y < H; ++y)
    {
        for (int x = 0; x < 4; ++x)
        {
            const unsigned char* p = pixel(buffer, x, y);
            if (p[0] != 37)
            {
                ++painted;
                TASK_CHECK(p[0] == p[1]);
                TASK_CHECK(p[1] == p[2]);
            }
        }
    }
    TASK_CHECK(painted > 0);
    return 0;
}

static int lcd_fallback_bgr_skew()
{
    // A rotated path with opaque destination still writes the requested
    // rectangle in BGR byte order via the grayscale fallback.
    agg::path_storage path = axis_aligned_path();
    agg::trans_affine rotation;
    rotation.rotate(0.35);
    std::vector<unsigned char> rgb = blank_buffer();
    std::vector<unsigned char> bgr = blank_buffer();

    TASK_CHECK(agg::render_lcd_text(path, rotation, rgb.data(), W, H, 3 * W,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::gray);
    TASK_CHECK(agg::render_lcd_text(path, rotation, bgr.data(), W, H, 3 * W,
                                    0, 0, W, H, true, true, white()) ==
               agg::LcdTextResult::gray);

    for (int y = 0; y < H; ++y)
    {
        for (int x = 0; x < W; ++x)
        {
            const unsigned char* p = pixel(rgb, x, y);
            const unsigned char* q = pixel(bgr, x, y);
            TASK_CHECK(p[0] == q[2]);
            TASK_CHECK(p[1] == q[1]);
            TASK_CHECK(p[2] == q[0]);
        }
    }
    int painted = 0;
    for (unsigned char v : rgb)
    {
        if (v) ++painted;
    }
    TASK_CHECK(painted > 0);
    return 0;
}

static int lcd_invalid_arguments()
{
    agg::path_storage path = asymmetric_slanted_path();
    agg::trans_affine identity;
    std::vector<unsigned char> buffer = blank_buffer();

    TASK_CHECK(agg::render_lcd_text(path, identity, 0, W, H, 3 * W,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::invalid);
    TASK_CHECK(agg::render_lcd_text(path, identity, buffer.data(), 0, H, 3 * W,
                                    0, 0, 0, H, false, true, white()) ==
               agg::LcdTextResult::invalid);
    TASK_CHECK(agg::render_lcd_text(path, identity, buffer.data(), W, H, 3 * W - 1,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::invalid);
    TASK_CHECK(agg::render_lcd_text(path, identity, buffer.data(), W, H, -1,
                                    0, 0, W, H, false, true, white()) ==
               agg::LcdTextResult::invalid);
    return 0;
}

//------------------------------------------------------------------------
// Registration
//------------------------------------------------------------------------
extern const task_case task_cases[] = {
    {"lcdOrder",    "basic",        lcd_order_basic},
    {"lcdOrder",    "edge",         lcd_order_edge_profile},
    {"lcdOrder",    "alphaLinear",  lcd_order_alpha_linear},

    {"lcdTile",     "splitTwo",     lcd_tile_split_two},
    {"lcdTile",     "splitMany",    lcd_tile_split_many},
    {"lcdTile",     "subrects",     lcd_tile_subrects_and_stride},

    {"lcdFallback", "transparent",  lcd_fallback_transparent},
    {"lcdFallback", "skew",         lcd_fallback_skew},
    {"lcdFallback", "rotateClip",   lcd_fallback_rotate_and_clip},
    {"lcdFallback", "bgrSkew",      lcd_fallback_bgr_skew},
    {"lcdFallback", "invalid",      lcd_invalid_arguments},
};

extern const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
