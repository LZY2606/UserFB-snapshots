// Regression cases for the LCD subpixel text entry point.
//
// Three groups are registered for the task driver:
//   lcdOrder    - RGB vs BGR strip ordering on asymmetric slanted edges.
//   lcdTile     - redrawing in pieces reproduces the whole-image output,
//                 including at tile boundaries that cut through coverage.
//   lcdFallback - transparent destinations, rotation/shear and bad
//                 arguments either fall back to gray or reject cleanly.
//
// The shape deliberately has slanted, asymmetric edges (and several
// disjoint bars) so that R, G and B strip coverages differ and any
// ordering mistake shows up as a byte mismatch.

#include "check.h"
#include "agg_lcd_text.h"
#include "agg_renderer_base.h"
#include "agg_renderer_scanline.h"
#include "agg_pixfmt_rgb.h"
#include "agg_rasterizer_scanline_aa.h"
#include "agg_scanline_u.h"

#include <cstring>
#include <cmath>

namespace
{
    using agg::LcdTextResult;

    const int kWidth  = 24;
    const int kHeight = 24;
    const int kStride = kWidth * 3;
    const int kBytes  = kWidth * kHeight * 3;

    //----------------------------------------------------------------
    // A slanted bar.  With a positive slant the right edge leans right
    // on the bottom, giving different left/right strip coverages.
    //----------------------------------------------------------------
    void add_bar(agg::path_storage& p,
                 double x0, double y0, double x1, double y1, double slant)
    {
        p.move_to(x0 + slant, y0);
        p.line_to(x1 + slant, y0);
        p.line_to(x1 - slant, y1);
        p.line_to(x0 - slant, y1);
        p.close_polygon();
    }

    //----------------------------------------------------------------
    // Test glyph: several disjoint slanted bars crossing the middle of
    // the canvas, so both halves of a two-tile split cut through them.
    //----------------------------------------------------------------
    void build_glyph(agg::path_storage& p)
    {
        add_bar(p,  3.2,  2.6,  7.4, 21.1,  0.9);   // left stem
        add_bar(p, 10.1,  3.3, 14.6, 20.2, -0.7);   // middle stem
        add_bar(p, 17.0,  2.1, 21.3, 21.6,  0.5);   // right stem
        // Horizontal cross bar with slanted ends.
        p.move_to( 2.4, 11.1);
        p.line_to(22.2, 10.4);
        p.line_to(22.0, 13.6);
        p.line_to( 2.2, 14.1);
        p.close_polygon();
    }

    void fill_background(unsigned char* buf, unsigned char v)
    {
        std::memset(buf, v, kBytes);
    }

    // Draw the glyph as one whole-image LCD pass.
    LcdTextResult draw_full(unsigned char* buf, const agg::trans_affine& m,
                            bool bgr, agg::rgba8 fg)
    {
        agg::path_storage p;
        build_glyph(p);
        return agg::render_lcd_text(p, m, buf, kWidth, kHeight, kStride,
                                    0, 0, kWidth, kHeight, bgr, true, fg);
    }

    //----------------------------------------------------------------
    // Byte-offset helpers.
    //----------------------------------------------------------------
    inline int pixel(int x, int y) { return (y * kWidth + x) * 3; }

    // Count pixels whose R and B channels differ (i.e. real subpixel
    // coloring rather than gray).
    int colored_pixels(const unsigned char* buf)
    {
        int n = 0;
        for(int i = 0; i < kWidth * kHeight; ++i)
            if(buf[i * 3 + 0] != buf[i * 3 + 2]) ++n;
        return n;
    }

    //----------------------------------------------------------------
    // lcdOrder
    //----------------------------------------------------------------
    int order_rgb_edges()
    {
        unsigned char buf[kBytes];
        fill_background(buf, 0);
        const agg::trans_affine id;
        TASK_CHECK(draw_full(buf, id, false, agg::rgba8(255, 255, 255))
                   == LcdTextResult::lcd);

        // The solid interior is exactly the opaque foreground.
        TASK_CHECK(buf[pixel(12, 12)] == 255);
        TASK_CHECK(buf[pixel(12, 12) + 1] == 255);
        TASK_CHECK(buf[pixel(12, 12) + 2] == 255);

        // Some edge pixels are genuinely colored.
        TASK_CHECK(colored_pixels(buf) > 10);

        // On the subtly slanted cross-bar edges, R and B disagree.
        int left = -1, right = -1;
        for(int x = 2; x < kWidth - 2; ++x)
        {
            const int o = pixel(x, 12);
            if(buf[o + 0] != buf[o + 2])
            {
                if(left < 0) left = x;
                right = x;
            }
        }
        TASK_CHECK(left >= 0);
        TASK_CHECK(right > left);
        // Consecutive RGB strips: the leading (left) edge leans on the
        // left strip, the trailing (right) edge on the right strip.
        TASK_CHECK(buf[pixel(left, 12) + 0] < buf[pixel(left, 12) + 2]);
        TASK_CHECK(buf[pixel(right, 12) + 0] > buf[pixel(right, 12) + 2]);
        return 0;
    }

    int order_bgr_swap()
    {
        unsigned char rgb[kBytes], bgr[kBytes];
        fill_background(rgb, 0);
        fill_background(bgr, 0);
        const agg::trans_affine id;
        agg::rgba8 fg(255, 255, 255);
        TASK_CHECK(draw_full(rgb, id, false, fg) == LcdTextResult::lcd);
        TASK_CHECK(draw_full(bgr, id, true,  fg) == LcdTextResult::lcd);

        int differences = 0;
        for(int i = 0; i < kWidth * kHeight; ++i)
        {
            const int o = i * 3;
            TASK_CHECK(bgr[o + 0] == rgb[o + 2]);
            TASK_CHECK(bgr[o + 1] == rgb[o + 1]);
            TASK_CHECK(bgr[o + 2] == rgb[o + 0]);
            if(rgb[o + 0] != rgb[o + 2]) ++differences;
        }
        // The swap must actually be doing something.
        TASK_CHECK(differences > 10);
        return 0;
    }

    int order_colored_foreground()
    {
        // A saturated foreground: interior must reproduce it exactly and
        // its three channels stay independent.
        unsigned char buf[kBytes];
        fill_background(buf, 70);            // opaque gray background
        const agg::trans_affine id;
        const agg::rgba8 fg(230, 40, 170, 255);
        TASK_CHECK(draw_full(buf, id, false, fg) == LcdTextResult::lcd);
        const int body = pixel(12, 12);
        TASK_CHECK(buf[body + 0] == 230);
        TASK_CHECK(buf[body + 1] == 40);
        TASK_CHECK(buf[body + 2] == 170);
        TASK_CHECK(colored_pixels(buf) > 10);
        return 0;
    }

    int order_alpha_linear()
    {
        // 50% alpha white over black: linear-light blend encodes to ~188.
        unsigned char buf[kBytes];
        fill_background(buf, 0);
        const agg::trans_affine id;
        TASK_CHECK(draw_full(buf, id, false, agg::rgba8(255, 255, 255, 128))
                   == LcdTextResult::lcd);
        // A fully covered interior region: pick the cross bar centre.
        int x = -1, y = 12;
        for(int i = 6; i < kWidth - 6; ++i)
            if(buf[pixel(i, 12) + 0] != 0) { x = i; break; }
        TASK_CHECK(x >= 0);
        const int v = buf[pixel(x, y) + 0];
        TASK_CHECK(v >= 185 && v <= 191);
        return 0;
    }

    //----------------------------------------------------------------
    // lcdTile
    //----------------------------------------------------------------
    int tile_horizontal()
    {
        unsigned char full[kBytes], tiled[kBytes];
        fill_background(full, 0);
        fill_background(tiled, 0);
        const agg::trans_affine id;
        agg::rgba8 fg(255, 255, 255);

        TASK_CHECK(draw_full(full, id, false, fg) == LcdTextResult::lcd);

        agg::path_storage p;
        build_glyph(p);
        TASK_CHECK(agg::render_lcd_text(p, id, tiled, kWidth, kHeight, kStride,
                                        0, 0, 11, kHeight, false, true, fg)
                   == LcdTextResult::lcd);
        TASK_CHECK(agg::render_lcd_text(p, id, tiled, kWidth, kHeight, kStride,
                                        11, 0, kWidth, kHeight, false, true, fg)
                   == LcdTextResult::lcd);

        TASK_CHECK(std::memcmp(full, tiled, kBytes) == 0);
        return 0;
    }

    int tile_vertical()
    {
        unsigned char full[kBytes], tiled[kBytes];
        fill_background(full, 0);
        fill_background(tiled, 0);
        const agg::trans_affine id;
        agg::rgba8 fg(255, 255, 255);

        TASK_CHECK(draw_full(full, id, true, fg) == LcdTextResult::lcd);

        agg::path_storage p;
        build_glyph(p);
        TASK_CHECK(agg::render_lcd_text(p, id, tiled, kWidth, kHeight, kStride,
                                        0, 0, kWidth, 9, true, true, fg)
                   == LcdTextResult::lcd);
        TASK_CHECK(agg::render_lcd_text(p, id, tiled, kWidth, kHeight, kStride,
                                        0, 9, kWidth, kHeight, true, true, fg)
                   == LcdTextResult::lcd);
        TASK_CHECK(std::memcmp(full, tiled, kBytes) == 0);
        return 0;
    }

    int tile_quadrants()
    {
        unsigned char full[kBytes], tiled[kBytes];
        fill_background(full, 200);
        fill_background(tiled, 200);
        const agg::rgba8 fg(20, 90, 240, 200);

        // A slight non-uniform affine (axis aligned, so still LCD).
        const agg::trans_affine m(1.03, 0.0, 0.0, 0.97, 0.31, -0.22);
        TASK_CHECK(draw_full(full, m, false, fg) == LcdTextResult::lcd);

        agg::path_storage p;
        build_glyph(p);
        // Uneven 3x3 tiling; boundaries fall inside slanted edge coverage.
        const int xs[4] = { 0, 7, 16, kWidth };
        const int ys[4] = { 0, 10, 18, kHeight };
        for(int i = 0; i < 3; ++i)
        {
            for(int j = 0; j < 3; ++j)
            {
                TASK_CHECK(agg::render_lcd_text(p, m, tiled,
                                                kWidth, kHeight, kStride,
                                                xs[i], ys[j], xs[i + 1], ys[j + 1],
                                                false, true, fg)
                           == LcdTextResult::lcd);
            }
        }
        TASK_CHECK(std::memcmp(full, tiled, kBytes) == 0);
        return 0;
    }

    int tile_clipped_rectangle()
    {
        // A rectangle that starts inside heavy edge coverage, with a
        // non-zero origin, must still match the whole-image pixels.
        unsigned char full[kBytes], tiled[kBytes];
        fill_background(full, 0);
        fill_background(tiled, 0);
        const agg::trans_affine id;
        agg::rgba8 fg(255, 255, 255);

        TASK_CHECK(draw_full(full, id, false, fg) == LcdTextResult::lcd);

        agg::path_storage p;
        build_glyph(p);
        TASK_CHECK(agg::render_lcd_text(p, id, tiled, kWidth, kHeight, kStride,
                                        4, 5, 20, 19, false, true, fg)
                   == LcdTextResult::lcd);

        // Only the rectangle may change; everywhere else matches the
        // background of the untouched full buffer.
        for(int y = 0; y < kHeight; ++y)
        {
            for(int x = 0; x < kWidth; ++x)
            {
                const int o = pixel(x, y);
                if(x >= 4 && x < 20 && y >= 5 && y < 19)
                {
                    TASK_CHECK(tiled[o + 0] == full[o + 0]);
                    TASK_CHECK(tiled[o + 1] == full[o + 1]);
                    TASK_CHECK(tiled[o + 2] == full[o + 2]);
                }
                else
                {
                    TASK_CHECK(tiled[o + 0] == 0);
                    TASK_CHECK(tiled[o + 1] == 0);
                    TASK_CHECK(tiled[o + 2] == 0);
                }
            }
        }
        return 0;
    }

    //----------------------------------------------------------------
    // lcdFallback
    //----------------------------------------------------------------
    int fallback_transparent()
    {
        unsigned char buf[kBytes];
        std::memset(buf, 37, kBytes);
        agg::path_storage p;
        build_glyph(p);
        const agg::trans_affine id;
        TASK_CHECK(agg::render_lcd_text(p, id, buf, kWidth, kHeight, kStride,
                                        0, 0, kWidth, kHeight, false, false,
                                        agg::rgba8(255, 255, 255))
                   == LcdTextResult::gray);
        for(int i = 0; i < kBytes; ++i)
            TASK_CHECK(buf[i] == 37);
        return 0;
    }

    int fallback_skew_gray()
    {
        unsigned char buf[kBytes];
        fill_background(buf, 0);
        agg::path_storage p;
        build_glyph(p);
        // shy / shx non-zero -> shear, must fall back.
        const agg::trans_affine skew(1.0, 0.08, 0.04, 1.0, 0.0, 0.0);
        TASK_CHECK(agg::render_lcd_text(p, skew, buf, kWidth, kHeight, kStride,
                                        0, 0, kWidth, kHeight, false, true,
                                        agg::rgba8(255, 255, 255))
                   == LcdTextResult::gray);
        // Gray antialiasing writes an RGB surface with equal components.
        bool any = false;
        for(int i = 0; i < kWidth * kHeight; ++i)
        {
            TASK_CHECK(buf[i * 3 + 0] == buf[i * 3 + 1]);
            TASK_CHECK(buf[i * 3 + 1] == buf[i * 3 + 2]);
            if(buf[i * 3 + 0] != 0) any = true;
        }
        TASK_CHECK(any);
        return 0;
    }

    int fallback_rotation_gray()
    {
        unsigned char buf[kBytes];
        fill_background(buf, 0);
        agg::path_storage p;
        build_glyph(p);
        const agg::trans_affine rot(agg::trans_affine_rotation(0.12));
        TASK_CHECK(agg::render_lcd_text(p, rot, buf, kWidth, kHeight, kStride,
                                        2, 3, 21, 20, true, true,
                                        agg::rgba8(255, 255, 255))
                   == LcdTextResult::gray);
        bool any = false;
        for(int i = 0; i < kWidth * kHeight; ++i)
        {
            TASK_CHECK(buf[i * 3 + 0] == buf[i * 3 + 2]);
            if(buf[i * 3 + 0] != 0) any = true;
        }
        TASK_CHECK(any);
        return 0;
    }

    int fallback_transparent_skew_untouched()
    {
        // Transparent destination takes precedence: nothing is drawn even
        // when the transform would otherwise allow the gray fallback.
        unsigned char buf[kBytes];
        std::memset(buf, 91, kBytes);
        agg::path_storage p;
        build_glyph(p);
        const agg::trans_affine skew(1.0, 0.08, 0.04, 1.0, 0.0, 0.0);
        TASK_CHECK(agg::render_lcd_text(p, skew, buf, kWidth, kHeight, kStride,
                                        0, 0, kWidth, kHeight, false, false,
                                        agg::rgba8(255, 255, 255))
                   == LcdTextResult::gray);
        for(int i = 0; i < kBytes; ++i)
            TASK_CHECK(buf[i] == 91);
        return 0;
    }

    int fallback_invalid_arguments()
    {
        unsigned char buf[kBytes];
        std::memset(buf, 12, kBytes);
        agg::path_storage p;
        build_glyph(p);
        const agg::trans_affine id;
        const agg::rgba8 fg(255, 255, 255);

        // Degenerate transform.
        const agg::trans_affine degenerate(0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
        TASK_CHECK(agg::render_lcd_text(p, degenerate, buf,
                                        kWidth, kHeight, kStride,
                                        0, 0, kWidth, kHeight, false, true, fg)
                   == LcdTextResult::invalid);

        // Empty / inverted rectangle.
        TASK_CHECK(agg::render_lcd_text(p, id, buf, kWidth, kHeight, kStride,
                                        8, 8, 8, 12, false, true, fg)
                   == LcdTextResult::invalid);
        TASK_CHECK(agg::render_lcd_text(p, id, buf, kWidth, kHeight, kStride,
                                        8, 8, 4, 12, false, true, fg)
                   == LcdTextResult::invalid);

        // Null destination.
        TASK_CHECK(agg::render_lcd_text(p, id, 0, kWidth, kHeight, kStride,
                                        0, 0, kWidth, kHeight, false, true, fg)
                   == LcdTextResult::invalid);

        // Stride too small for the width.
        TASK_CHECK(agg::render_lcd_text(p, id, buf, kWidth, kHeight, kWidth,
                                        0, 0, kWidth, kHeight, false, true, fg)
                   == LcdTextResult::invalid);

        // Nothing may have been written by any of the above.
        for(int i = 0; i < kBytes; ++i)
            TASK_CHECK(buf[i] == 12);
        return 0;
    }

    int fallback_gray_matches_plain()
    {
        // The opaque gray fallback must equal AGG's regular gray path on
        // an RGB surface for the same transform.
        unsigned char got[kBytes], ref[kBytes];
        fill_background(got, 0);
        fill_background(ref, 0);
        agg::path_storage p;
        build_glyph(p);
        const agg::trans_affine skew(1.0, 0.08, 0.04, 1.0, 0.0, 0.0);
        const agg::rgba8 fg(255, 255, 255);

        TASK_CHECK(agg::render_lcd_text(p, skew, got, kWidth, kHeight, kStride,
                                        0, 0, kWidth, kHeight, false, true, fg)
                   == LcdTextResult::gray);

        agg::rendering_buffer rbuf(ref, kWidth, kHeight, kStride);
        agg::pixfmt_rgb24 fmt(rbuf);
        agg::renderer_base<agg::pixfmt_rgb24> ren(fmt);
        agg::rasterizer_scanline_aa<> ras;
        agg::scanline_u8 sl;

        // Flatten + transform the same path independently.
        agg::path_storage tp;
        p.rewind(0);
        for(;;)
        {
            double x = 0, y = 0;
            unsigned cmd = p.vertex(&x, &y);
            if(agg::is_stop(cmd)) break;
            if(agg::is_vertex(cmd))
            {
                skew.transform(&x, &y);
                if(agg::is_move_to(cmd)) tp.move_to(x, y);
                else tp.line_to(x, y);
            }
            else if(agg::is_close(cmd))
            {
                tp.close_polygon();
            }
        }
        ras.add_path(tp);
        agg::render_scanlines_aa_solid(ras, sl, ren, fg);

        TASK_CHECK(std::memcmp(got, ref, kBytes) == 0);
        return 0;
    }
}

const struct task_case task_cases[] =
{
    { "lcdOrder",    "rgbEdges",        order_rgb_edges },
    { "lcdOrder",    "bgrSwap",         order_bgr_swap },
    { "lcdOrder",    "coloredFg",       order_colored_foreground },
    { "lcdOrder",    "alphaLinear",     order_alpha_linear },

    { "lcdTile",     "horizontal",      tile_horizontal },
    { "lcdTile",     "vertical",        tile_vertical },
    { "lcdTile",     "quadrants",       tile_quadrants },
    { "lcdTile",     "clippedRect",     tile_clipped_rectangle },

    { "lcdFallback", "transparent",     fallback_transparent },
    { "lcdFallback", "skewGray",        fallback_skew_gray },
    { "lcdFallback", "rotationGray",    fallback_rotation_gray },
    { "lcdFallback", "transparentSkew", fallback_transparent_skew_untouched },
    { "lcdFallback", "invalidArgs",     fallback_invalid_arguments },
    { "lcdFallback", "grayMatches",     fallback_gray_matches_plain },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
