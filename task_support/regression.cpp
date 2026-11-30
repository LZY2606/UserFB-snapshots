// Regression tests for the LCD sub-pixel scanline entry.
//
// Three groups are registered:
//   lcdOrder    - RGB/BGR strip ordering on an asymmetric slanted outline
//   lcdTile     - full-surface render vs. arbitrary tiled redraws
//   lcdFallback - grayscale fallback for transparent surfaces and for
//                 rotated/sheared outlines, plus invalid-argument handling
//
// The driver (task_support/driver.c) is plain C, so the exported table uses
// C linkage.
#include "agg_lcd_text.h"

#include <cstring>
#include <cmath>

#include "agg_pixfmt_rgb.h"
#include "agg_rasterizer_scanline_aa.h"
#include "agg_renderer_base.h"
#include "agg_renderer_scanline.h"
#include "agg_scanline_u.h"
#include "agg_conv_transform.h"

#include "check.h"

namespace
{
    const int W = 10;
    const int H = 10;

    // A quadrilateral whose two slanted edges have different slopes, so the
    // sub-pixel fringes on either side cannot be a symmetric artifact.
    agg::path_storage slanted_path()
    {
        agg::path_storage p;
        p.move_to(1.2, 1.0);
        p.line_to(6.8, 2.0);
        p.line_to(6.8, 7.0);
        p.line_to(2.3, 6.2);
        p.close_polygon();
        return p;
    }

    const agg::rgba8 kFg(210, 120, 30);

    const unsigned char* px(const unsigned char* buf, int x, int y)
    {
        return buf + 3 * (y * W + x);
    }

    // Reference grayscale-AA pipeline, the established entry the LCD
    // renderer is supposed to fall back onto.
    void reference_gray(const agg::path_storage& path,
                        const agg::trans_affine& mtx,
                        unsigned char* rgb,
                        int x0, int y0, int x1, int y1)
    {
        agg::rendering_buffer rbuf(rgb, unsigned(W), unsigned(H), 3 * W);
        agg::pixfmt_rgb24 fmt(rbuf);
        agg::renderer_base<agg::pixfmt_rgb24> ren(fmt);
        if(x1 > x0 && y1 > y0) ren.clip_box(x0, y0, x1 - 1, y1 - 1);

        agg::path_storage local(path);
        agg::conv_transform<agg::path_storage> tr(local,
                            const_cast<agg::trans_affine&>(mtx));
        agg::rasterizer_scanline_aa<> ras;
        agg::scanline_u8 sl;
        ras.add_path(tr);
        agg::render_scanlines_aa_solid(ras, sl, ren, kFg);
    }

    agg::trans_affine rotation_mtx()
    {
        const double a = 0.35;
        const double ca = std::cos(a), sa = std::sin(a);
        return agg::trans_affine(ca, sa, -sa, ca, 4.5, 4.5);
    }

    agg::trans_affine shear_mtx()
    {
        return agg::trans_affine(1.0, 0.07, 0.04, 1.0, 0.0, 0.0);
    }

    //------------------------------------------------------------- lcdOrder
    int order_rgb_bgr()
    {
        agg::path_storage path = slanted_path();
        const agg::trans_affine id;
        unsigned char rgb[W * H * 3] = {};
        unsigned char bgr[W * H * 3] = {};
        // BGR swaps the edge strip *coverages*; color channels stay tied to
        // their byte positions, so the exact byte-swap identity is checked
        // with a neutral foreground on the zeroed opaque background.
        const agg::rgba8 white(255, 255, 255);

        TASK_CHECK(agg::render_lcd_text(path, id, rgb, W, H, 3 * W,
                                        0, 0, W, H, false, true, white)
                   == agg::LcdTextResult::lcd);
        TASK_CHECK(agg::render_lcd_text(path, id, bgr, W, H, 3 * W,
                                        0, 0, W, H, true, true, white)
                   == agg::LcdTextResult::lcd);

        // BGR only exchanges the two edge strips: every pixel is the RGB
        // pixel with the R and B bytes swapped, green untouched.
        for(int i = 0; i < W * H; ++i)
        {
            TASK_CHECK(bgr[3 * i]     == rgb[3 * i + 2]);
            TASK_CHECK(bgr[3 * i + 1] == rgb[3 * i + 1]);
            TASK_CHECK(bgr[3 * i + 2] == rgb[3 * i]);
        }

        // The slanted outline must produce visible sub-pixel fringing, in
        // opposite orders on the two sides of the shape.
        bool saw_red_heavy = false, saw_blue_heavy = false, saw_fringe = false;
        for(int y = 0; y < H; ++y)
        for(int x = 0; x < W; ++x)
        {
            const unsigned char* q = px(rgb, x, y);
            if(int(q[0]) != int(q[2])) saw_fringe = true;
            if(q[0] > q[2]) saw_red_heavy = true;
            if(q[2] > q[0]) saw_blue_heavy = true;
        }
        TASK_CHECK(saw_fringe);
        TASK_CHECK(saw_red_heavy);
        TASK_CHECK(saw_blue_heavy);
        return 0;
    }

    int order_interior_and_background()
    {
        agg::path_storage path = slanted_path();
        const agg::trans_affine id;
        unsigned char rgb[W * H * 3] = {};

        TASK_CHECK(agg::render_lcd_text(path, id, rgb, W, H, 3 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::lcd);

        // A pixel well inside the outline is fully covered on all three
        // strips, so it keeps the exact foreground sRGB color.
        const unsigned char* inside = px(rgb, 5, 4);
        TASK_CHECK(inside[0] == kFg.r);
        TASK_CHECK(inside[1] == kFg.g);
        TASK_CHECK(inside[2] == kFg.b);

        // Pixels away from the outline keep the known opaque background.
        TASK_CHECK(px(rgb, 0, 0)[0] == 0);
        TASK_CHECK(px(rgb, 0, 0)[1] == 0);
        TASK_CHECK(px(rgb, 0, 0)[2] == 0);
        TASK_CHECK(px(rgb, 9, 9)[0] == 0);
        return 0;
    }

    //-------------------------------------------------------------- lcdTile
    int tile_two_halves()
    {
        agg::path_storage path = slanted_path();
        const agg::trans_affine id;
        unsigned char full[W * H * 3] = {};
        unsigned char tiled[W * H * 3] = {};

        TASK_CHECK(agg::render_lcd_text(path, id, full, W, H, 3 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::lcd);

        // The split cuts straight through slanted edges; the filter reaches
        // two strips across the boundary, yet the redraw must match exactly.
        TASK_CHECK(agg::render_lcd_text(path, id, tiled, W, H, 3 * W,
                                        0, 0, 3, H, false, true, kFg)
                   == agg::LcdTextResult::lcd);
        TASK_CHECK(agg::render_lcd_text(path, id, tiled, W, H, 3 * W,
                                        3, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::lcd);
        TASK_CHECK(std::memcmp(full, tiled, sizeof full) == 0);
        return 0;
    }

    int tile_many_rects()
    {
        agg::path_storage path = slanted_path();
        const agg::trans_affine id;
        unsigned char full[W * H * 3] = {};
        unsigned char tiled[W * H * 3] = {};

        TASK_CHECK(agg::render_lcd_text(path, id, full, W, H, 3 * W,
                                        0, 0, W, H, true, true, kFg)
                   == agg::LcdTextResult::lcd);

        // The image is cut into disjoint small pieces (the actual redraw
        // model): a grid of uneven tiles, with some rectangles extending
        // past the surface and others empty. Each pixel is drawn exactly
        // once, so the assembled result must equal the full-surface render.
        const int gx[] = { -2, 0, 3, 7, W + 4 };
        const int gy[] = { -1, 0, 2, 6, H + 2 };
        for(int j = 0; j < 4; ++j)
        for(int i = 0; i < 4; ++i)
        {
            TASK_CHECK(agg::render_lcd_text(path, id, tiled, W, H, 3 * W,
                                            gx[i], gy[j], gx[i + 1], gy[j + 1],
                                            true, true, kFg)
                       == agg::LcdTextResult::lcd);
        }
        TASK_CHECK(std::memcmp(full, tiled, sizeof full) == 0);
        return 0;
    }

    int tile_over_background()
    {
        agg::path_storage path = slanted_path();
        const agg::trans_affine id;
        unsigned char full[W * H * 3];
        unsigned char tiled[W * H * 3];
        for(int i = 0; i < W * H * 3; ++i)
        {
            full[i] = tiled[i] = (unsigned char)((i * 37 + 11) & 0xFF);
        }

        TASK_CHECK(agg::render_lcd_text(path, id, full, W, H, 3 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::lcd);
        TASK_CHECK(agg::render_lcd_text(path, id, tiled, W, H, 3 * W,
                                        0, 0, 4, H, false, true, kFg)
                   == agg::LcdTextResult::lcd);
        TASK_CHECK(agg::render_lcd_text(path, id, tiled, W, H, 3 * W,
                                        4, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::lcd);
        TASK_CHECK(std::memcmp(full, tiled, sizeof full) == 0);
        return 0;
    }

    //----------------------------------------------------------- lcdFallback
    int fallback_transparent_surface()
    {
        agg::path_storage path = slanted_path();
        const agg::trans_affine id;
        unsigned char buf[W * H * 3];
        std::memset(buf, 37, sizeof buf);

        // The caller owns compositing on its transparent surface: no RGB
        // write happens and the gray result identifies the fallback.
        TASK_CHECK(agg::render_lcd_text(path, id, buf, W, H, 3 * W,
                                        0, 0, W, H, false, false, kFg)
                   == agg::LcdTextResult::gray);
        for(unsigned char v : buf) TASK_CHECK(v == 37);

        // Partial redraw rectangles behave the same way.
        TASK_CHECK(agg::render_lcd_text(path, id, buf, W, H, 3 * W,
                                        2, 1, 7, 6, true, false, kFg)
                   == agg::LcdTextResult::gray);
        for(unsigned char v : buf) TASK_CHECK(v == 37);
        return 0;
    }

    int fallback_rotation()
    {
        agg::path_storage path = slanted_path();
        agg::trans_affine mtx = rotation_mtx();
        unsigned char got[W * H * 3] = {};
        unsigned char ref[W * H * 3] = {};

        TASK_CHECK(agg::render_lcd_text(path, mtx, got, W, H, 3 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::gray);
        reference_gray(path, mtx, ref, 0, 0, W, H);
        TASK_CHECK(std::memcmp(got, ref, sizeof got) == 0);

        // With a neutral foreground, grayscale AA (unlike the LCD route)
        // applies one coverage to all channels, so the three bytes stay
        // equal wherever it drew.
        const agg::rgba8 white(255, 255, 255);
        unsigned char neutral[W * H * 3] = {};
        TASK_CHECK(agg::render_lcd_text(path, mtx, neutral, W, H, 3 * W,
                                        0, 0, W, H, false, true, white)
                   == agg::LcdTextResult::gray);
        bool drew = false;
        for(int i = 0; i < W * H; ++i)
        {
            if(neutral[3 * i] || neutral[3 * i + 1] || neutral[3 * i + 2])
                drew = true;
            TASK_CHECK(neutral[3 * i]     == neutral[3 * i + 1]);
            TASK_CHECK(neutral[3 * i + 1] == neutral[3 * i + 2]);
        }
        TASK_CHECK(drew);
        return 0;
    }

    int fallback_shear()
    {
        agg::path_storage path = slanted_path();
        agg::trans_affine mtx = shear_mtx();
        unsigned char got[W * H * 3] = {};
        unsigned char ref[W * H * 3] = {};

        TASK_CHECK(agg::render_lcd_text(path, mtx, got, W, H, 3 * W,
                                        0, 0, W, H, true, true, kFg)
                   == agg::LcdTextResult::gray);
        reference_gray(path, mtx, ref, 0, 0, W, H);
        TASK_CHECK(std::memcmp(got, ref, sizeof got) == 0);
        return 0;
    }

    int fallback_clipped_rect()
    {
        // An opaque rotated outline redrawn tile by tile must equal the
        // grayscale reference clipped to the very same half-open rectangle.
        agg::path_storage path = slanted_path();
        agg::trans_affine mtx = rotation_mtx();
        unsigned char got[W * H * 3] = {};
        unsigned char ref[W * H * 3] = {};

        const int rects[][4] =
        {
            {0, 0, 4, H}, {4, 0, W, H},
            {2, 1, 8, 4}, {-2, -1, 3, 3}, {7, 6, W + 3, H + 3}
        };
        for(unsigned i = 0; i < sizeof(rects) / sizeof(rects[0]); ++i)
        {
            TASK_CHECK(agg::render_lcd_text(path, mtx, got, W, H, 3 * W,
                                            rects[i][0], rects[i][1],
                                            rects[i][2], rects[i][3],
                                            false, true, kFg)
                       == agg::LcdTextResult::gray);
            reference_gray(path, mtx, ref,
                           rects[i][0], rects[i][1],
                           rects[i][2], rects[i][3]);
        }
        TASK_CHECK(std::memcmp(got, ref, sizeof got) == 0);
        return 0;
    }

    int fallback_not_overeager()
    {
        // Axis-aligned transforms, including mirrors, keep the LCD route.
        agg::path_storage path = slanted_path();
        const agg::trans_affine id;
        const agg::trans_affine mirror(-1.0, 0.0, 0.0, 1.0,
                                       double(W) - 0.5, 0.0);
        unsigned char buf[W * H * 3] = {};
        TASK_CHECK(agg::render_lcd_text(path, id, buf, W, H, 3 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::lcd);
        std::memset(buf, 0, sizeof buf);
        TASK_CHECK(agg::render_lcd_text(path, mirror, buf, W, H, 3 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::lcd);
        return 0;
    }

    int fallback_invalid_arguments()
    {
        agg::path_storage path = slanted_path();
        const agg::trans_affine id;
        const agg::trans_affine degenerate(0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
        unsigned char buf[W * H * 3];
        std::memset(buf, 37, sizeof buf);

        TASK_CHECK(agg::render_lcd_text(path, id, 0, W, H, 3 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::invalid);
        TASK_CHECK(agg::render_lcd_text(path, id, buf, 0, H, 3 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::invalid);
        TASK_CHECK(agg::render_lcd_text(path, id, buf, W, H, 3 * W,
                                        4, 0, 2, H, false, true, kFg)
                   == agg::LcdTextResult::invalid);
        TASK_CHECK(agg::render_lcd_text(path, id, buf, W, H, 2 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::invalid);
        TASK_CHECK(agg::render_lcd_text(path, degenerate, buf, W, H, 3 * W,
                                        0, 0, W, H, false, true, kFg)
                   == agg::LcdTextResult::invalid);
        for(unsigned char v : buf) TASK_CHECK(v == 37);
        return 0;
    }
}

const struct task_case task_cases[] =
{
    { "lcdOrder",    "rgbBgrSwap",          order_rgb_bgr },
    { "lcdOrder",    "interiorAndBackground", order_interior_and_background },
    { "lcdTile",     "twoHalves",           tile_two_halves },
    { "lcdTile",     "manyRects",           tile_many_rects },
    { "lcdTile",     "overBackground",      tile_over_background },
    { "lcdFallback", "transparentSurface",  fallback_transparent_surface },
    { "lcdFallback", "rotation",            fallback_rotation },
    { "lcdFallback", "shear",               fallback_shear },
    { "lcdFallback", "clippedRect",         fallback_clipped_rect },
    { "lcdFallback", "notOvereager",        fallback_not_overeager },
    { "lcdFallback", "invalidArguments",    fallback_invalid_arguments }
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
