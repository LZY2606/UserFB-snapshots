//----------------------------------------------------------------------------
// Anti-Grain Geometry - Version 2.4
//
// LCD (subpixel) text rendering on an opaque RGB surface.
//
// This is an optional entry point on top of the regular AGG scanline
// rasterizer.  It renders a vector path into a 3-bytes-per-pixel RGB buffer
// using per-strip (RGB/BGR) horizontal coverage and the classic
// [1 2 3 2 1] / 9 subpixel filter.  Everything that the LCD route cannot
// handle faithfully (transparent destinations, rotation/shear) is reported
// back to the caller through LcdTextResult so that the ordinary gray
// antialiasing pipeline can be used instead.
//----------------------------------------------------------------------------
#ifndef AGG_LCD_TEXT_INCLUDED
#define AGG_LCD_TEXT_INCLUDED

#include "agg_path_storage.h"
#include "agg_trans_affine.h"
#include "agg_color_rgba.h"

namespace agg
{

    //------------------------------------------------------------------
    // Result of render_lcd_text():
    //
    //   lcd     - the path was rendered through the subpixel LCD route.
    //   gray    - the LCD route was not applicable.  When the surface is
    //             known to be opaque the same rectangle was filled using
    //             the ordinary gray antialiasing (three identical color
    //             components); otherwise no pixel was touched and the
    //             caller is expected to use its normal transparent
    //             compositing chain.
    //   invalid - the arguments or the transform are unusable.  No pixel
    //             was touched.
    //------------------------------------------------------------------
    enum class LcdTextResult
    {
        lcd,
        gray,
        invalid
    };

    //--------------------------------------------------------------------
    // Render a path into an RGB surface with horizontal subpixel coverage.
    //
    // path       - untransformed source geometry.
    // transform  - actual device transform.  Only its linear part is
    //              inspected: rotation/shear select the gray fallback.
    // rgb        - destination buffer, 3 bytes per pixel in RGB order.
    // width/height - surface size in device pixels.
    // stride     - distance between rows in bytes.
    // x0,y0,x1,y1 - redraw rectangle, left/top closed, right/bottom open,
    //              in device pixel coordinates.
    // bgr        - panel stripe order.  The byte order of the buffer is
    //              always RGB; bgr only swaps which edge strip drives
    //              which color channel.
    // opaque     - true when the destination buffer already contains an
    //              opaque background.  false means no RGB bytes are
    //              written and LcdTextResult::gray is returned.
    // foreground - source color and alpha (sRGB encoded, like the rest of
    //              the 8-bit AGG colors).
    //--------------------------------------------------------------------
    LcdTextResult render_lcd_text(path_storage& path,
                                  const trans_affine& transform,
                                  unsigned char* rgb,
                                  int width, int height, int stride,
                                  int x0, int y0, int x1, int y1,
                                  bool bgr,
                                  bool opaque,
                                  rgba8 foreground);

}

#endif
