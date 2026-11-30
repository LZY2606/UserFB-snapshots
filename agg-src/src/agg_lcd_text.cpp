//----------------------------------------------------------------------------
// Anti-Grain Geometry - Version 2.4
// Copyright (C) 2002-2005 Maxim Shemanarev (http://www.antigrain.com)
//
// Permission to copy, use, modify, sell and distribute this software
// is granted provided this copyright notice appears in all copies.
// This software is provided "as is" without express or implied
// warranty, and with no claim as to its suitability for any purpose.
//
//----------------------------------------------------------------------------
//
// Implementation of the LCD sub-pixel scanline renderer.
// See agg_lcd_text.h for the contract and the fallback semantics.
//
//----------------------------------------------------------------------------
#include "agg_lcd_text.h"

#include <cmath>
#include <cstring>

#include "agg_array.h"
#include "agg_conv_transform.h"
#include "agg_gamma_lut.h"
#include "agg_pixfmt_rgb.h"
#include "agg_rasterizer_scanline_aa.h"
#include "agg_renderer_base.h"
#include "agg_renderer_scanline.h"
#include "agg_scanline_u.h"

namespace agg
{
    namespace lcd_text_detail
    {
        // Three ordered strips per device pixel; coverage is measured on a
        // grid whose horizontal resolution is three times the device grid.
        enum lcd_constants_e
        {
            strips_per_pixel = 3
        };

        //------------------------------------------------axis_aligned_transform
        // The sub-pixel route only makes sense while the panel strips stay
        // horizontal: the linear part of the device transform may scale and
        // mirror, but neither shear nor rotate. The translation is irrelevant
        // for this test.
        static bool axis_aligned_transform(const trans_affine& mtx)
        {
            const double tol = 1e-12 *
                (1.0 + std::fabs(mtx.sx)  + std::fabs(mtx.sy) +
                       std::fabs(mtx.shx) + std::fabs(mtx.shy));
            return std::fabs(mtx.shx) < tol &&
                   std::fabs(mtx.shy) < tol;
        }

        static bool degenerate_transform(const trans_affine& mtx)
        {
            const double scale =
                std::fabs(mtx.sx)  + std::fabs(mtx.sy) +
                std::fabs(mtx.shx) + std::fabs(mtx.shy);
            if(scale < 1e-12) return true;
            return std::fabs(mtx.determinant()) < 1e-14 * scale * scale;
        }

        //-------------------------------------------------------render_gray_aa
        // The existing grayscale anti-aliasing pipeline, used both for the
        // explicit fallback and for rotated/sheared opaque surfaces.
        static LcdTextResult render_gray_aa(const path_storage& path,
                                            const trans_affine& mtx,
                                            unsigned char* rgb,
                                            int width, int height, int stride,
                                            int cx0, int cy0, int cx1, int cy1,
                                            rgba8 foreground)
        {
            rendering_buffer rbuf(rgb, unsigned(width), unsigned(height), stride);
            pixfmt_rgb24 fmt(rbuf);
            renderer_base<pixfmt_rgb24> ren(fmt);
            ren.clip_box(cx0, cy0, cx1 - 1, cy1 - 1);

            // The vertex-source protocol mutates its iteration state, so
            // work on a private copy of the caller's path.
            path_storage local_path(path);
            conv_transform<path_storage> transformed(local_path,
                                const_cast<trans_affine&>(mtx));
            rasterizer_scanline_aa<> ras;
            scanline_u8 sl;
            ras.add_path(transformed);
            render_scanlines_aa_solid(ras, sl, ren, foreground);
            return gray;
        }

        // Decode an sRGB 8-bit channel to linear light (float in [0,1]).
        static double linear_from_srgb(unsigned char v)
        {
            return sRGB_conv<float>::rgb_from_sRGB(v);
        }

        // Encode a linear [0,1] channel back to an 8-bit sRGB value.
        static unsigned char srgb_from_linear(double v)
        {
            if(v <= 0.0) return 0;
            if(v >= 1.0) return 255;
            return sRGB_conv<float>::rgb_to_sRGB(float(v));
        }

        // Raw coverage of strip s, zero outside the collected range
        // (i.e. outside the surface).
        static AGG_INLINE unsigned char
        raw_cover(const unsigned char* raw, int strip_lo, int strip_hi, int s)
        {
            return (s >= strip_lo && s < strip_hi)
                       ? raw[s - strip_lo] : 0;
        }

        //--------------------------------------------------------render_lcd_aa
        static LcdTextResult render_lcd_aa(const path_storage& path,
                                           const trans_affine& mtx,
                                           unsigned char* rgb,
                                           int width, int height, int stride,
                                           int cx0, int cy0, int cx1, int cy1,
                                           bool bgr, rgba8 fg)
        {
            // The caller has already intersected the clipping rect with the
            // surface, so height only reaches this function through cy1.
            (void)height;

            // Rasterize in a space whose x coordinate counts sub-pixel
            // strips: u = 3 * device_x. With AGG's convention
            // x' = x*sx + y*shx + tx, y' = x*shy + y*sy + ty, this is
            // diag(3,1) * mtx, so the vertical grid keeps device-pixel
            // resolution while the horizontal grid is tripled.
            trans_affine strip_mtx(mtx.sx  * strips_per_pixel,
                                   mtx.shy,
                                   mtx.shx * strips_per_pixel,
                                   mtx.sy,
                                   mtx.tx  * strips_per_pixel,
                                   mtx.ty);

            // The vertex-source protocol mutates its iteration state, so
            // work on a private copy of the caller's path.
            path_storage local_path(path);
            conv_transform<path_storage> transformed(local_path, strip_mtx);
            rasterizer_scanline_aa<> ras;
            scanline32_u8 sl;
            ras.add_path(transformed);
            if(!ras.rewind_scanlines()) return lcd;
            sl.reset(ras.min_x(), ras.max_x());

            // Raw strip coverages are needed one strip beyond each side of
            // the output range because the [1,2,3,2,1]/9 kernel reaches two
            // strips sideways. Filtering happens before output clipping, so
            // a partial redraw sees exactly the same filtered values as a
            // full-surface render.
            const int strip_lo = (3 * cx0 - 2 > 0) ? 3 * cx0 - 2 : 0;
            const int strip_hi = (3 * cx1 + 2 < 3 * width) ? 3 * cx1 + 2
                                                            : 3 * width;
            const unsigned strip_count = unsigned(strip_hi - strip_lo);

            pod_array<unsigned char> raw;
            raw.resize(strip_count);

            const double fg_a    = fg.a / 255.0;
            const double fg_lin[3] =
            {
                linear_from_srgb(fg.r),
                linear_from_srgb(fg.g),
                linear_from_srgb(fg.b)
            };

            while(ras.sweep_scanline(sl))
            {
                const int y = sl.y();
                if(y < cy0 || y >= cy1) continue;

                std::memset(raw.data(), 0, strip_count);

                // Collect the per-strip coverages of this scanline.
                unsigned num_spans = sl.num_spans();
                scanline32_u8::iterator span = sl.begin();
                while(num_spans--)
                {
                    int sx = span->x;
                    const int len = span->len;
                    const unsigned char* covers = span->covers;
                    for(int i = 0; i < len; ++i)
                    {
                        const int s = sx + i;
                        if(s >= strip_lo && s < strip_hi)
                        {
                            raw[unsigned(s - strip_lo)] = covers[i];
                        }
                    }
                    ++span;
                }

                // Filter the raw strip coverages with [1,2,3,2,1]/9 before
                // any output clipping, so partial redraws match a full render.
                const unsigned char* raw_row = raw.data();
                unsigned char* row = rgb + (long)y * stride;

                for(int px = cx0; px < cx1; ++px)
                {
                    const int s0 = strips_per_pixel * px;
                    unsigned cover[3];
                    for(int k = 0; k < 3; ++k)
                    {
                        const int s = s0 + k;
                        const unsigned sum =
                            unsigned(raw_cover(raw_row, strip_lo, strip_hi, s - 2)) +
                            2u * unsigned(raw_cover(raw_row, strip_lo, strip_hi, s - 1)) +
                            3u * unsigned(raw_cover(raw_row, strip_lo, strip_hi, s    )) +
                            2u * unsigned(raw_cover(raw_row, strip_lo, strip_hi, s + 1)) +
                            unsigned(raw_cover(raw_row, strip_lo, strip_hi, s + 2));
                        cover[k] = sum / 9u;
                    }

                    // BGR panels exchange the two edge strips; green stays.
                    const unsigned cover_r = cover[bgr ? 2 : 0];
                    const unsigned cover_g = cover[1];
                    const unsigned cover_b = cover[bgr ? 0 : 2];
                    if((cover_r | cover_g | cover_b) == 0) continue;

                    unsigned char* dst = row + 3 * px;
                    const unsigned chan_cover[3] = { cover_r, cover_g,
                                                     cover_b };
                    for(int c = 0; c < 3; ++c)
                    {
                        if(chan_cover[c] == 0) continue;
                        const double a =
                            (chan_cover[c] / 255.0) * fg_a;
                        const double bg = linear_from_srgb(dst[c]);
                        const double blended =
                            bg * (1.0 - a) + fg_lin[c] * a;
                        dst[c] = srgb_from_linear(blended);
                    }
                }
            }
            return lcd;
        }
    }

    //-----------------------------------------------------------------
    LcdTextResult render_lcd_text(const path_storage& path,
                                  const trans_affine& mtx,
                                  unsigned char* rgb,
                                  int width, int height, int stride,
                                  int x0, int y0, int x1, int y1,
                                  bool bgr, bool opaque,
                                  rgba8 foreground)
    {
        if(rgb == 0 || width <= 0 || height <= 0 ||
           stride < 3 * width ||
           x0 > x1 || y0 > y1 ||
           lcd_text_detail::degenerate_transform(mtx))
        {
            return invalid;
        }

        // Clip the half-open redraw rectangle to the surface.
        int cx0 = x0, cy0 = y0, cx1 = x1, cy1 = y1;
        if(cx0 < 0) cx0 = 0;
        if(cy0 < 0) cy0 = 0;
        if(cx1 > width)  cx1 = width;
        if(cy1 > height) cy1 = height;
        if(cx0 >= cx1 || cy0 >= cy1)
        {
            // Nothing to do; the request itself was still valid.
            return opaque ? lcd : gray;
        }

        // Transparent surface or external compositing over an unknown
        // background: the RGB face is not touched and the caller keeps the
        // grayscale entry of its own compositing chain.
        if(!opaque) return gray;

        if(!lcd_text_detail::axis_aligned_transform(mtx))
        {
            // Rotation or shear: the horizontal strip model no longer
            // matches the geometry, so draw this opaque block with the
            // established grayscale anti-aliasing pipeline.
            return lcd_text_detail::render_gray_aa(path, mtx, rgb,
                                                   width, height, stride,
                                                   cx0, cy0, cx1, cy1,
                                                   foreground);
        }

        return lcd_text_detail::render_lcd_aa(path, mtx, rgb,
                                              width, height, stride,
                                              cx0, cy0, cx1, cy1,
                                              bgr, foreground);
    }
}
