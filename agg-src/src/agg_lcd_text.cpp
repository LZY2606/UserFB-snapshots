//----------------------------------------------------------------------------
// Anti-Grain Geometry - Version 2.4
//
// LCD subpixel text rendering on an opaque RGB surface.
//
// Implementation notes
// --------------------
//  * The source path is rasterized with the ordinary scanline antialiasing
//    engine, but the rasterizer runs on a horizontally tripled grid
//    (3x cells per device pixel).  This is the same trick AGG's
//    ras_conv_int_3x converter uses for its outline renderer; we reuse it
//    here so every device pixel receives three independent horizontal
//    coverage values.
//  * The three coverage values are then filtered with the classic
//    [1 2 3 2 1] / 9 kernel along the strip sequence  R G B R G B ...
//    before any pixel is written.  Because filtering happens first and
//    clipping second, a redraw rectangle boundary never changes the color
//    of a pixel: the neighborhood that feeds the kernel is always the
//    full, unclipped one.
//  * Compositing is done on linearized sRGB values (per channel), then the
//    result is encoded back to 8 bits.
//  * Kernel weights are integral.  The filter is split into a per-strip
//    numerator (sum of weight * unfiltered coverage) and a common
//    denominator that also absorbs the foreground alpha.  Deriving the
//    effective coverage as `numerator / denominator` means a strip that is
//    fully covered by an opaque foreground gets exactly the foreground
//    color, with no rounding drift introduced by the fractional alpha.
//
// The AGG snapshot this file ships with is header-only (the .cpp files of
// the original distribution are absent), so curve flattening and affine
// application are done inline below rather than through conv_curve /
// conv_transform, whose out-of-line members would not link.
//----------------------------------------------------------------------------

#include "agg_lcd_text.h"
#include "agg_renderer_base.h"
#include "agg_renderer_scanline.h"
#include "agg_pixfmt_rgb.h"
#include "agg_rasterizer_scanline_aa.h"
#include "agg_rasterizer_sl_clip.h"
#include "agg_scanline_u.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace agg
{

    namespace
    {
        //----------------------------------------------------------------
        // Horizontal subpixel sampling.  Every device pixel spans three
        // strips; with ras_conv_int_3x the rasterizer cell index is
        // exactly the strip index.
        //----------------------------------------------------------------
        enum lcd_scale_e
        {
            lcd_strips = 3
        };

        // 24.8 integer rasterizer coordinates tripled in X safely hold
        // normal device coordinates.
        typedef rasterizer_scanline_aa_nogamma<rasterizer_sl_clip_int_3x>
            lcd_rasterizer_type;
        typedef scanline32_u8 lcd_scanline_type;

        //----------------------------------------------------------------
        // Transform validity without trans_affine::is_valid(), which is
        // declared but not defined in this header-only snapshot.
        //----------------------------------------------------------------
        inline bool lcd_transform_is_valid(const trans_affine& m)
        {
            const double d = m.determinant();
            if(!(d == d)) return false;                 // NaN
            if(std::fabs(d) < 1e-14) return false;      // degenerate
            if(!(m.sx == m.sx) || !(m.shy == m.shy) ||
               !(m.shx == m.shx) || !(m.sy == m.sy) ||
               !(m.tx == m.tx) || !(m.ty == m.ty))
            {
                return false;
            }
            return true;
        }

        //----------------------------------------------------------------
        // Feed a path_storage, transformed by `m`, into any rasterizer
        // exposing move_to_d / line_to_d / close_polygon.  Bezier
        // commands are flattened; the segment count is derived from the
        // control polygon length and the transform's average scale.
        //----------------------------------------------------------------
        template<class Rasterizer>
        void feed_path(Rasterizer& ras,
                       path_storage& path,
                       const trans_affine& m)
        {
            const double scale = (m.scale() > 0.0) ? m.scale() : 1.0;
            double px = 0.0, py = 0.0;      // current point, source space
            double sx = 0.0, sy = 0.0;      // subpath start
            bool have_current = false;

            auto emit = [&](double x, double y) {
                double dx = x, dy = y;
                m.transform(&dx, &dy);
                ras.line_to_d(dx, dy);
            };

            path.rewind(0);
            for(;;)
            {
                double x = 0.0, y = 0.0;
                unsigned cmd = path.vertex(&x, &y);
                if(is_stop(cmd)) break;

                if(is_move_to(cmd))
                {
                    double dx = x, dy = y;
                    m.transform(&dx, &dy);
                    ras.move_to_d(dx, dy);
                    px = sx = x;
                    py = sy = y;
                    have_current = true;
                }
                else if(is_line_to(cmd))
                {
                    if(have_current) emit(x, y);
                    px = x;
                    py = y;
                }
                else if(is_curve3(cmd))
                {
                    double cx = x, cy = y;
                    unsigned c2 = path.vertex(&x, &y);
                    if(is_stop(c2)) break;
                    if(have_current)
                    {
                        const double d = std::sqrt((cx - px) * (cx - px) +
                                                   (cy - py) * (cy - py)) +
                                         std::sqrt((x - cx) * (x - cx) +
                                                   (y - cy) * (y - cy));
                        int n = int(std::ceil(d * scale / 0.5));
                        if(n < 2) n = 2;
                        if(n > 256) n = 256;
                        for(int i = 1; i <= n; ++i)
                        {
                            const double t = double(i) / double(n);
                            const double u = 1.0 - t;
                            emit(u * u * px + 2.0 * u * t * cx + t * t * x,
                                 u * u * py + 2.0 * u * t * cy + t * t * y);
                        }
                    }
                    px = x;
                    py = y;
                }
                else if(is_curve4(cmd))
                {
                    double c1x = x, c1y = y;
                    if(is_stop(path.vertex(&x, &y))) break;
                    double c2x = x, c2y = y;
                    if(is_stop(path.vertex(&x, &y))) break;
                    if(have_current)
                    {
                        const double d =
                            std::sqrt((c1x - px) * (c1x - px) +
                                      (c1y - py) * (c1y - py)) +
                            std::sqrt((c2x - c1x) * (c2x - c1x) +
                                      (c2y - c1y) * (c2y - c1y)) +
                            std::sqrt((x - c2x) * (x - c2x) +
                                      (y - c2y) * (y - c2y));
                        int n = int(std::ceil(d * scale / 0.5));
                        if(n < 2) n = 2;
                        if(n > 256) n = 256;
                        for(int i = 1; i <= n; ++i)
                        {
                            const double t = double(i) / double(n);
                            const double u = 1.0 - t;
                            const double u2 = u * u;
                            const double t2 = t * t;
                            emit(u2 * u * px + 3.0 * u2 * t * c1x +
                                 3.0 * u * t2 * c2x + t2 * t * x,
                                 u2 * u * py + 3.0 * u2 * t * c1y +
                                 3.0 * u * t2 * c2y + t2 * t * y);
                        }
                    }
                    px = x;
                    py = y;
                }
                else if(is_close(cmd))
                {
                    ras.close_polygon();
                    px = sx;
                    py = sy;
                }
            }
        }

        //----------------------------------------------------------------
        // Strip-space coverage buffer.  For every scanline we keep the
        // *unfiltered* coverage of the strips that can influence the
        // redraw rectangle, plus one strip of context on each side.  The
        // context is what makes filtering independent of the rectangle
        // position.
        //----------------------------------------------------------------
        class coverage_run
        {
        public:
            coverage_run() : m_data(), m_min(0), m_max(0) {}

            void reset(int min_strip, int max_strip)
            {
                int count = max_strip - min_strip + 1;
                if(count < 0) count = 0;
                if(unsigned(count) > m_data.size())
                {
                    m_data.resize(unsigned(count));
                }
                m_min = min_strip;
                m_max = max_strip;
                std::memset(m_data.data(), 0, unsigned(count) * sizeof(m_data[0]));
            }

            void set(int strip, unsigned value)
            {
                if(strip < m_min || strip > m_max) return;
                m_data[strip - m_min] = value;
            }

            unsigned get(int strip) const
            {
                if(strip < m_min || strip > m_max) return 0;
                return m_data[strip - m_min];
            }

            int min_strip() const { return m_min; }
            int max_strip() const { return m_max; }

        private:
            pod_array<unsigned> m_data;
            int                 m_min;
            int                 m_max;
        };

        //----------------------------------------------------------------
        // sRGB transfer functions, matching agg_gamma_functions.h.
        // Values are in 0..1.
        //----------------------------------------------------------------
        inline double lcd_srgb_to_linear(double v)
        {
            return (v <= 0.04045) ? (v / 12.92) : std::pow((v + 0.055) / 1.055, 2.4);
        }

        inline double lcd_linear_to_srgb(double v)
        {
            if(v <= 0.0) return 0.0;
            if(v >= 1.0) return 1.0;
            return (v <= 0.0031308) ? (v * 12.92) :
                   (1.055 * std::pow(v, 1.0 / 2.4) - 0.055);
        }

        // Double-precision table used by the compositing loop.
        struct linear_lut
        {
            linear_lut()
            {
                for(int i = 0; i < 256; ++i)
                    m_value[i] = lcd_srgb_to_linear(double(i) / 255.0);
            }
            double operator[](int i) const { return m_value[i]; }
        private:
            double m_value[256];
        };

        //----------------------------------------------------------------
        // Composite one component on linear values.
        //   background / foreground - sRGB bytes
        //   num / den               - filtered coverage fraction
        //----------------------------------------------------------------
        inline unsigned char lcd_composite(unsigned char background,
                                           unsigned char foreground,
                                           unsigned num,
                                           unsigned den,
                                           const linear_lut& lut)
        {
            if(num == 0 || den == 0) return background;
            if(num >= den) return foreground;

            const double cover = double(num) / double(den);
            const double bg = lut[int(background)];
            const double fg = lut[int(foreground)];
            const double linear = bg + (fg - bg) * cover;
            const double encoded = lcd_linear_to_srgb(linear);

            int value = iround(encoded * 255.0);
            if(value < 0) value = 0;
            if(value > 255) value = 255;
            return (unsigned char)(value);
        }

        //----------------------------------------------------------------
        // [1 2 3 2 1] numerator for one strip.  A neighbor outside the
        // stored context contributes nothing: the context already covers
        // the whole filter reach, and pixels outside the rasterizer's
        // clip box have zero coverage by definition.
        //----------------------------------------------------------------
        inline unsigned lcd_filtered_num(const coverage_run& run, int strip)
        {
            const unsigned c  = run.get(strip);
            const unsigned l1 = (strip - 1 >= run.min_strip()) ? run.get(strip - 1) : 0;
            const unsigned l2 = (strip - 2 >= run.min_strip()) ? run.get(strip - 2) : 0;
            const unsigned r1 = (strip + 1 <= run.max_strip()) ? run.get(strip + 1) : 0;
            const unsigned r2 = (strip + 2 <= run.max_strip()) ? run.get(strip + 2) : 0;
            return c * 3 + (l1 + r1) * 2 + (l2 + r2);
        }

        //----------------------------------------------------------------
        // Store a scanline's spans into the coverage run.  Spans are in
        // strip coordinates; each cell carries its own 0..255 coverage.
        //----------------------------------------------------------------
        void gather_scanline(const lcd_scanline_type& sl, coverage_run& run)
        {
            unsigned num_spans = sl.num_spans();
            lcd_scanline_type::const_iterator span = sl.begin();
            while(num_spans--)
            {
                const int     x      = span->x;
                const int     len    = span->len;
                const int8u*  covers = span->covers;

                int lo = x;
                int hi = x + len;
                if(hi <= run.min_strip() || lo > run.max_strip())
                {
                    ++span;
                    continue;
                }
                if(lo < run.min_strip()) lo = run.min_strip();
                if(hi > run.max_strip() + 1) hi = run.max_strip() + 1;

                for(int s = lo; s < hi; ++s)
                    run.set(s, covers[s - x]);

                ++span;
            }
        }

        //----------------------------------------------------------------
        // Strip 0/1/2 -> destination byte R/G/B.  On a BGR panel the edge
        // strip order is swapped; the buffer byte order stays RGB.
        //----------------------------------------------------------------
        inline int strip_to_byte(int strip, bool bgr)
        {
            return bgr ? (2 - strip) : strip;
        }

        //----------------------------------------------------------------
        // Write one scanline.
        //   num   = sum(weight * 0..255 coverage), max 9 * 255
        //   alpha = foreground alpha, 0..255
        // The effective coverage is
        //   (num / (9 * 255)) * (alpha / 255)
        // which is exactly 1 for a fully covered strip and an opaque
        // foreground, so solid interiors render as the exact foreground
        // color without rounding drift.
        //----------------------------------------------------------------
        void render_row(const coverage_run& run,
                        unsigned char* row,
                        int row_width,
                        int x0, int x1, bool bgr,
                        const rgba8& foreground,
                        const linear_lut& lut)
        {
            enum { den_base = 9 * 255 * 255 };

            const unsigned char fg[3] = { foreground.r, foreground.g, foreground.b };
            const unsigned alpha = foreground.a;
            if(alpha == 0) return;

            for(int x = x0; x < x1; ++x)
            {
                if(x < 0 || x >= row_width) continue;

                const int base_strip = x * lcd_strips;
                unsigned char* px = row + std::ptrdiff_t(x) * 3;
                for(int strip = 0; strip < lcd_strips; ++strip)
                {
                    const unsigned num =
                        lcd_filtered_num(run, base_strip + strip) * alpha;
                    if(num == 0) continue;
                    const int dest = strip_to_byte(strip, bgr);
                    px[dest] = lcd_composite(px[dest], fg[dest],
                                             num, unsigned(den_base), lut);
                }
            }
        }

        //----------------------------------------------------------------
        // Ordinary gray antialiasing into the opaque RGB surface.  Used
        // for the opaque-but-not-LCD (rotated/sheared) fallback.
        //----------------------------------------------------------------
        void render_gray(path_storage& path,
                         const trans_affine& transform,
                         unsigned char* rgb,
                         int width, int height, int stride,
                         int x0, int y0, int x1, int y1,
                         const rgba8& foreground)
        {
            agg::rendering_buffer buf(rgb, unsigned(width), unsigned(height),
                                      stride);
            pixfmt_rgb24 fmt(buf);
            renderer_base<pixfmt_rgb24> ren(fmt);
            ren.clip_box(x0, y0, x1 - 1, y1 - 1);

            rasterizer_scanline_aa<> ras;
            ras.clip_box(double(x0), double(y0), double(x1), double(y1));
            scanline_u8 sl;

            feed_path(ras, path, transform);
            render_scanlines_aa_solid(ras, sl, ren, foreground);
        }
    }

    //------------------------------------------------------------------------
    LcdTextResult render_lcd_text(path_storage& path,
                                  const trans_affine& transform,
                                  unsigned char* rgb,
                                  int width, int height, int stride,
                                  int x0, int y0, int x1, int y1,
                                  bool bgr,
                                  bool opaque,
                                  rgba8 foreground)
    {
        //------------------------------------------------------------------
        // Argument checking.  A bad argument must never touch the buffer.
        //------------------------------------------------------------------
        if(rgb == 0 || width <= 0 || height <= 0) return LcdTextResult::invalid;
        if(x1 <= x0 || y1 <= y0) return LcdTextResult::invalid;
        if(!lcd_transform_is_valid(transform)) return LcdTextResult::invalid;
        if(std::abs(stride) < width * 3) return LcdTextResult::invalid;

        //------------------------------------------------------------------
        // Transparent destination: the LCD kernel needs a known opaque
        // background.  Write nothing and let the caller use its own grey
        // pipeline / compositing chain.
        //------------------------------------------------------------------
        if(!opaque)
        {
            return LcdTextResult::gray;
        }

        //------------------------------------------------------------------
        // Rotation and shear invalidate horizontal strip sampling.  The
        // destination is opaque, so write this rectangle with the plain
        // gray antialiasing path directly.
        //------------------------------------------------------------------
        if(transform.shy != 0.0 || transform.shx != 0.0)
        {
            const int gx0 = std::max(x0, 0);
            const int gy0 = std::max(y0, 0);
            const int gx1 = std::min(x1, width);
            const int gy1 = std::min(y1, height);
            if(gx1 > gx0 && gy1 > gy0)
            {
                render_gray(path, transform, rgb, width, height, stride,
                            gx0, gy0, gx1, gy1, foreground);
            }
            return LcdTextResult::gray;
        }

        //------------------------------------------------------------------
        // Clamp the redraw rectangle to the surface.
        //------------------------------------------------------------------
        const int cx0 = std::max(x0, 0);
        const int cy0 = std::max(y0, 0);
        const int cx1 = std::min(x1, width);
        const int cy1 = std::min(y1, height);
        if(cx1 <= cx0 || cy1 <= cy0) return LcdTextResult::lcd;

        // One pixel of context each side is enough for the 1-2-3-2-1
        // kernel.  The rasterizer is clipped to the whole surface, never
        // to the redraw rectangle: clipping geometry to a smaller box
        // changes subpixel rounding, which would make a tiled redraw
        // differ from a whole-image pass.  All rectangle clipping is
        // therefore done on the fully filtered output below.
        const int run_lo = (cx0 - 1) * lcd_strips - 2;
        const int run_hi = cx1 * lcd_strips + 2;

        lcd_rasterizer_type ras;
        ras.clip_box(0.0, 0.0, double(width), double(height));

        feed_path(ras, path, transform);

        lcd_scanline_type sl;
        coverage_run run;
        const linear_lut lut;

        if(!ras.rewind_scanlines()) return LcdTextResult::lcd;

        // AGG's rendering_buffer convention: a negative stride means the
        // pointer addresses the bottom row and rows run towards lower
        // addresses (start = buf - (height-1)*stride).
        unsigned char* row0 = (stride < 0)
            ? rgb - std::ptrdiff_t(height - 1) * std::ptrdiff_t(stride)
            : rgb;

        sl.reset(ras.min_x(), ras.max_x());
        while(ras.sweep_scanline(sl))
        {
            const int y = sl.y();
            if(y < cy0 || y >= cy1) continue;

            run.reset(run_lo, run_hi);
            gather_scanline(sl, run);

            unsigned char* row =
                row0 + std::ptrdiff_t(y) * std::ptrdiff_t(stride);
            render_row(run, row, width, cx0, cx1, bgr, foreground, lut);
        }
        return LcdTextResult::lcd;
    }

}
