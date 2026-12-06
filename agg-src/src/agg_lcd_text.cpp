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
// LCD subpixel text rendering to an opaque RGB surface.
//----------------------------------------------------------------------------

#include "agg_lcd_text.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "agg_basics.h"
#include "agg_gamma_functions.h"
#include "agg_pixfmt_rgb.h"
#include "agg_rasterizer_scanline_aa.h"
#include "agg_renderer_base.h"
#include "agg_renderer_scanline.h"
#include "agg_scanline_u.h"

namespace agg
{
    namespace
    {
        // The [1 2 3 2 1]/9 diffusion filter reaches two strips on either
        // side of a device pixel.  A tile therefore needs two extra strips
        // of raw coverage on each side so that its boundary pixels are
        // identical to those produced by a full-row render.
        const int lcd_filter_taps = 2;

        // Curve flattening tolerance, in device pixels.
        const double lcd_flatness = 0.2;

        inline bool finite_affine(const trans_affine& m)
        {
            return std::isfinite(m.sx) && std::isfinite(m.shy) &&
                   std::isfinite(m.shx) && std::isfinite(m.sy) &&
                   std::isfinite(m.tx) && std::isfinite(m.ty);
        }

        // Subpixel rendering is only meaningful when the linear part of the
        // device transform is a positive, axis-aligned scale.  Rotation,
        // shear and reflection change the stripe direction and fall back to
        // the regular grayscale anti-aliasing pipeline.
        inline bool lcd_transform_compatible(const trans_affine& m)
        {
            if (!finite_affine(m)) return false;
            if (m.sx <= 0.0 || m.sy <= 0.0) return false;

            double scale = std::max(1.0, std::max(std::fabs(m.sx), std::fabs(m.sy)));
            double eps = 1e-9 * scale;
            if (std::fabs(m.shx) > eps) return false;
            if (std::fabs(m.shy) > eps) return false;
            return true;
        }

        inline double clamp_unit(double v)
        {
            if (v < 0.0) return 0.0;
            if (v > 1.0) return 1.0;
            return v;
        }

        //--------------------------------------------------------------------
        // Flattened, device-space copy of a path_storage.  path_storage may
        // contain curve3/curve4 segments; the AGG curve implementations live
        // in a translation unit that is not part of this header-only export,
        // so curves are subdivided here, after the affine transform (an
        // affine map of Bezier control points is an exact affine map of the
        // curve).
        //--------------------------------------------------------------------
        class device_path
        {
        public:
            device_path(path_storage& source, const trans_affine& transform,
                        double x_scale = 1.0) :
                m_source(&source), m_transform(transform), m_x_scale(x_scale),
                m_pos(0)
            {
                build();
            }

            void rewind(unsigned)
            {
                m_pos = 0;
            }

            unsigned vertex(double* x, double* y)
            {
                if (m_pos >= m_cmds.size()) return path_cmd_stop;
                *x = m_x[m_pos];
                *y = m_y[m_pos];
                return m_cmds[m_pos++];
            }

        private:
            void emit(unsigned cmd, double x, double y)
            {
                m_cmds.push_back(cmd);
                m_x.push_back(x);
                m_y.push_back(y);
            }

            void emit_line(double x, double y)
            {
                if (m_cmds.size() &&
                    (m_cmds.back() == path_cmd_move_to ||
                     m_cmds.back() == path_cmd_line_to))
                {
                    // Skip zero-length segments; they contribute no area.
                    if (m_x.back() == x && m_y.back() == y) return;
                }
                emit(path_cmd_line_to, x, y);
            }

            void transform_point(double* x, double* y) const
            {
                m_transform.transform(x, y);
                // Apply the horizontal 3x expansion in device space, after
                // the caller's transform, so the rotate/shear test above
                // observes the real device matrix.
                *x *= m_x_scale;
            }

            // De Casteljau subdivision on the already transformed control
            // polygon.
            void flatten_quad(double x0, double y0,
                              double x1, double y1,
                              double x2, double y2,
                              unsigned depth)
            {
                double dx = x2 - x0;
                double dy = y2 - y0;
                double d = std::fabs((x1 - x0) * dy - (y1 - y0) * dx);
                double len2 = dx * dx + dy * dy;

                if (depth >= 16 || (d * d <= lcd_flatness * lcd_flatness * len2))
                {
                    emit_line(x2, y2);
                    return;
                }

                double x01 = (x0 + x1) * 0.5;
                double y01 = (y0 + y1) * 0.5;
                double x12 = (x1 + x2) * 0.5;
                double y12 = (y1 + y2) * 0.5;
                double xm  = (x01 + x12) * 0.5;
                double ym  = (y01 + y12) * 0.5;

                flatten_quad(x0, y0, x01, y01, xm, ym, depth + 1);
                flatten_quad(xm, ym, x12, y12, x2, y2, depth + 1);
            }

            void flatten_cubic(double x0, double y0,
                               double x1, double y1,
                               double x2, double y2,
                               double x3, double y3,
                               unsigned depth)
            {
                double dx = x3 - x0;
                double dy = y3 - y0;
                double d1 = std::fabs((x1 - x0) * dy - (y1 - y0) * dx);
                double d2 = std::fabs((x2 - x0) * dy - (y2 - y0) * dx);
                double len2 = dx * dx + dy * dy;

                if (depth >= 16 ||
                    (d1 * d1 <= lcd_flatness * lcd_flatness * len2 &&
                     d2 * d2 <= lcd_flatness * lcd_flatness * len2))
                {
                    emit_line(x3, y3);
                    return;
                }

                double x01 = (x0 + x1) * 0.5;
                double y01 = (y0 + y1) * 0.5;
                double x12 = (x1 + x2) * 0.5;
                double y12 = (y1 + y2) * 0.5;
                double x23 = (x2 + x3) * 0.5;
                double y23 = (y2 + y3) * 0.5;
                double x012 = (x01 + x12) * 0.5;
                double y012 = (y01 + y12) * 0.5;
                double x123 = (x12 + x23) * 0.5;
                double y123 = (y12 + y23) * 0.5;
                double xm = (x012 + x123) * 0.5;
                double ym = (y012 + y123) * 0.5;

                flatten_cubic(x0, y0, x01, y01, x012, y012, xm, ym, depth + 1);
                flatten_cubic(xm, ym, x123, y123, x23, y23, x3, y3, depth + 1);
            }

            void build()
            {
                m_source->rewind(0);

                double cx = 0.0, cy = 0.0;
                double x = 0.0, y = 0.0;
                unsigned cmd;
                while (!is_stop(cmd = m_source->vertex(&x, &y)))
                {
                    if (is_move_to(cmd))
                    {
                        transform_point(&x, &y);
                        emit(path_cmd_move_to, x, y);
                        cx = x;
                        cy = y;
                    }
                    else if (is_line_to(cmd))
                    {
                        transform_point(&x, &y);
                        emit_line(x, y);
                        cx = x;
                        cy = y;
                    }
                    else if (is_curve3(cmd))
                    {
                        double c1x = x, c1y = y;
                        double ex = 0.0, ey = 0.0;
                        m_source->vertex(&ex, &ey);
                        transform_point(&c1x, &c1y);
                        transform_point(&ex, &ey);
                        flatten_quad(cx, cy, c1x, c1y, ex, ey, 0);
                        cx = ex;
                        cy = ey;
                    }
                    else if (is_curve4(cmd))
                    {
                        double c1x = x, c1y = y;
                        double c2x = 0.0, c2y = 0.0;
                        double ex = 0.0, ey = 0.0;
                        m_source->vertex(&c2x, &c2y);
                        m_source->vertex(&ex, &ey);
                        transform_point(&c1x, &c1y);
                        transform_point(&c2x, &c2y);
                        transform_point(&ex, &ey);
                        flatten_cubic(cx, cy, c1x, c1y, c2x, c2y, ex, ey, 0);
                        cx = ex;
                        cy = ey;
                    }
                    else if (is_end_poly(cmd))
                    {
                        emit(is_close(cmd) ?
                                 (path_cmd_end_poly | path_flags_close) :
                                 unsigned(path_cmd_end_poly),
                             cx, cy);
                    }
                }
            }

            path_storage* m_source;
            trans_affine  m_transform;
            double        m_x_scale;
            std::vector<double>   m_x;
            std::vector<double>   m_y;
            std::vector<unsigned> m_cmds;
            std::size_t           m_pos;
        };

        template<class Rasterizer>
        void rasterize_path(Rasterizer& ras, path_storage& path,
                            const trans_affine& device_transform,
                            double x_scale,
                            double clip_x1, double clip_y1,
                            double clip_x2, double clip_y2)
        {
            device_path flattened(path, device_transform, x_scale);
            ras.reset_clipping();
            ras.clip_box(clip_x1, clip_y1, clip_x2, clip_y2);
            ras.add_path(flattened, 0);
        }

        template<class PixelFormat>
        void render_gray_to(renderer_base<PixelFormat>& ren, path_storage& path,
                            const trans_affine& device_transform,
                            int width, int height,
                            int x0, int y0, int x1, int y1, rgba8 foreground)
        {
            if (foreground.a == 0) return;
            if (!ren.clip_box(x0, y0, x1 - 1, y1 - 1)) return;

            // Keep the rasterizer clip independent of the redraw rectangle
            // for the same reason as the LCD path: AGG rounds clipped edge
            // intersections, so a rectangle-dependent clip box would make
            // adjoining tiles disagree on partly covered edge pixels.
            rasterizer_scanline_aa<> ras;
            rasterize_path(ras, path, device_transform, 1.0,
                           0.0, 0.0, double(width), double(height));
            scanline_u8 sl;
            render_scanlines_aa_solid(ras, sl, ren, foreground);
        }

        // Grayscale fallback onto a known opaque RGB surface.  The caller
        // recognizes the fallback by the returned LcdTextResult::gray.
        void render_gray_fallback(path_storage& path,
                                  const trans_affine& device_transform,
                                  unsigned char* rgb,
                                  int width, int height, int stride,
                                  int x0, int y0, int x1, int y1,
                                  bool bgr, rgba8 foreground)
        {
            rendering_buffer rgbuf(rgb, unsigned(width), unsigned(height), stride);
            if (bgr)
            {
                pixfmt_bgr24 pf(rgbuf);
                renderer_base<pixfmt_bgr24> ren(pf);
                render_gray_to(ren, path, device_transform,
                               width, height, x0, y0, x1, y1, foreground);
            }
            else
            {
                pixfmt_rgb24 pf(rgbuf);
                renderer_base<pixfmt_rgb24> ren(pf);
                render_gray_to(ren, path, device_transform,
                               width, height, x0, y0, x1, y1, foreground);
            }
        }

        // Decode the background sRGB component, blend the foreground in
        // linear light using the filtered strip coverage and the foreground
        // alpha, then re-encode to 8 bits.
        inline unsigned char blend_lcd_component(unsigned char background,
                                                 double foreground_linear,
                                                 double foreground_alpha,
                                                 double filtered_cover)
        {
            if (filtered_cover <= 0.0 || foreground_alpha <= 0.0)
            {
                return background;
            }
            double alpha = (filtered_cover / 255.0) * foreground_alpha;
            if (alpha <= 0.0) return background;
            if (alpha > 1.0) alpha = 1.0;

            double bg = sRGB_to_linear(double(background) / 255.0);
            double out = foreground_linear * alpha + bg * (1.0 - alpha);
            out = clamp_unit(out);
            int value = iround(linear_to_sRGB(out) * 255.0);
            if (value < 0) value = 0;
            if (value > 255) value = 255;
            return (unsigned char)value;
        }

        // [1 2 3 2 1]/9 over the raw triple-width coverage.  Cells outside
        // the collected window read as zero.  The result is kept as a
        // fractional coverage value: the diffusion kernel is defined on the
        // exact sample weights, and quantizing it early would introduce a
        // tile-independent but otherwise arbitrary rounding step.
        inline double lcd_filtered_cover(const unsigned char* covers, int count,
                                         int strip, int base_strip)
        {
            int i = strip - base_strip;
            int c0 = (i - 2 >= 0 && i - 2 < count) ? covers[i - 2] : 0;
            int c1 = (i - 1 >= 0 && i - 1 < count) ? covers[i - 1] : 0;
            int c2 = (i     >= 0 && i     < count) ? covers[i]     : 0;
            int c3 = (i + 1 >= 0 && i + 1 < count) ? covers[i + 1] : 0;
            int c4 = (i + 2 >= 0 && i + 2 < count) ? covers[i + 2] : 0;
            return double(c0 + 2 * c1 + 3 * c2 + 2 * c3 + c4) / 9.0;
        }

        // Collect one scanline of raw triple-width coverage into a dense
        // array.  Spans are clipped to the collected window cell by cell.
        inline void collect_lcd_scanline(const scanline32_u8& sl,
                                         unsigned char* covers,
                                         int base_strip, int count)
        {
            std::fill(covers, covers + count, 0);

            unsigned num_spans = sl.num_spans();
            scanline32_u8::const_iterator span = sl.begin();
            for (unsigned n = 0; n < num_spans; ++n, ++span)
            {
                long long x = span->x;
                long long len = span->len;
                const unsigned char* src = span->covers;

                if (len < 0)
                {
                    // Defensive: some scanline containers encode a solid
                    // run as a negative length with a single cover byte.
                    long long from = std::max<long long>(x, base_strip);
                    long long to = std::min<long long>(x - len, base_strip + count);
                    if (from >= to) continue;
                    unsigned char value = src[0];
                    for (long long k = from; k < to; ++k)
                    {
                        covers[k - base_strip] = value;
                    }
                    continue;
                }

                long long from = std::max<long long>(x, base_strip);
                long long to = std::min<long long>(x + len, base_strip + count);
                if (from >= to) continue;

                for (long long k = from; k < to; ++k)
                {
                    covers[k - base_strip] = src[k - x];
                }
            }
        }

        // LCD path: rasterize on the triple-width grid, diffuse the whole
        // scanline with [1 2 3 2 1]/9, then clip and write only the
        // requested device-pixel rectangle.
        void render_lcd(path_storage& path,
                        const trans_affine& device_transform,
                        unsigned char* rgb,
                        int width, int height, int stride,
                        int x0, int y0, int x1, int y1,
                        bool bgr, rgba8 foreground)
        {
            const int ix0 = std::max(0, x0);
            const int iy0 = std::max(0, y0);
            const int ix1 = std::min(width, x1);
            const int iy1 = std::min(height, y1);
            if (ix1 <= ix0 || iy1 <= iy0) return;

            // Raw sticks needed by the filter for this tile:
            // 3*ix0-2 .. 3*ix1+1 inclusive.
            const int base_strip = 3 * ix0 - lcd_filter_taps;
            const int cover_count = 3 * (ix1 - ix0) + 2 * lcd_filter_taps;

            // Rasterize on the triple-width grid: the standard AGG rasterizer
            // works in whole device pixels, so the path is expanded threefold
            // in device space and the resulting integer cells are the
            // subpixel strips.
            //
            // The rasterizer clip box is fixed to the whole surface, never
            // to the redraw rectangle.  AGG's line clipper rounds the
            // intersection points to its subpixel grid, so a tile-dependent
            // clip box would shift the coverage of slanted edges by a unit
            // and make tile junctions differ from a full-row render.  The
            // requested rectangle is applied later, to the filtered output.
            double clip_x1 = 0.0;
            double clip_x2 = 3.0 * double(width);
            double clip_y1 = 0.0;
            double clip_y2 = double(height);

            // Integer overflow guard: AGG works in 24.8 fixed point and the
            // horizontal 3x expansion eats two more bits, so a huge surface
            // would overflow the cell coordinates.
            const double coord_limit =
                double(poly_max_coord) / double(poly_subpixel_scale);
            if (clip_x2 >= coord_limit || clip_y2 >= coord_limit) return;

            rasterizer_scanline_aa<> ras;
            rasterize_path(ras, path, device_transform, 3.0,
                           clip_x1, clip_y1, clip_x2, clip_y2);

            if (!ras.rewind_scanlines()) return;

            scanline32_u8 sl;
            sl.reset(ras.min_x(), ras.max_x());

            std::vector<unsigned char> covers(cover_count);

            double foreground_alpha = double(foreground.a) / 255.0;
            double foreground_r = sRGB_to_linear(double(foreground.r) / 255.0);
            double foreground_g = sRGB_to_linear(double(foreground.g) / 255.0);
            double foreground_b = sRGB_to_linear(double(foreground.b) / 255.0);

            // Byte offsets of the R, G and B channels.  In BGR mode the
            // memory order is reversed, which also swaps the two edge strip
            // coverages as they are written out.
            int offset_r = bgr ? 2 : 0;
            int offset_g = 1;
            int offset_b = bgr ? 0 : 2;

            while (ras.sweep_scanline(sl))
            {
                int y = sl.y();
                if (y < iy0 || y >= iy1) continue;

                collect_lcd_scanline(sl, &covers[0], base_strip, cover_count);

                unsigned char* row =
                    rgb + std::ptrdiff_t(y) * std::ptrdiff_t(stride);

                for (int px = ix0; px < ix1; ++px)
                {
                    int strip = 3 * px;
                    double f0 = lcd_filtered_cover(&covers[0], cover_count,
                                                   strip + 0, base_strip);
                    double f1 = lcd_filtered_cover(&covers[0], cover_count,
                                                   strip + 1, base_strip);
                    double f2 = lcd_filtered_cover(&covers[0], cover_count,
                                                   strip + 2, base_strip);

                    if (f0 == 0.0 && f1 == 0.0 && f2 == 0.0) continue;

                    unsigned char* dst = row + std::ptrdiff_t(3 * px);
                    dst[offset_r] = blend_lcd_component(dst[offset_r],
                                                        foreground_r,
                                                        foreground_alpha, f0);
                    dst[offset_g] = blend_lcd_component(dst[offset_g],
                                                        foreground_g,
                                                        foreground_alpha, f1);
                    dst[offset_b] = blend_lcd_component(dst[offset_b],
                                                        foreground_b,
                                                        foreground_alpha, f2);
                }
            }
        }
    }

    //------------------------------------------------------------------------
    LcdTextResult render_lcd_text(path_storage& path,
                                  const trans_affine& device_transform,
                                  unsigned char* rgb,
                                  int width, int height, int stride,
                                  int x0, int y0, int x1, int y1,
                                  bool bgr, bool opaque,
                                  rgba8 foreground)
    {
        if (rgb == 0 || width <= 0 || height <= 0) return LcdTextResult::invalid;
        if (stride < 0 || stride < width * 3) return LcdTextResult::invalid;
        if (!finite_affine(device_transform)) return LcdTextResult::invalid;

        // Transparent destinations are composited by the caller; use the
        // regular grayscale entry point there.
        if (!opaque) return LcdTextResult::gray;

        if (!lcd_transform_compatible(device_transform))
        {
            // Rotation or shear: paint the requested rectangle of the known
            // opaque RGB surface with the old grayscale anti-aliasing path.
            render_gray_fallback(path, device_transform, rgb,
                                 width, height, stride,
                                 x0, y0, x1, y1, bgr, foreground);
            return LcdTextResult::gray;
        }

        render_lcd(path, device_transform, rgb,
                   width, height, stride,
                   x0, y0, x1, y1, bgr, foreground);
        return LcdTextResult::lcd;
    }
}
