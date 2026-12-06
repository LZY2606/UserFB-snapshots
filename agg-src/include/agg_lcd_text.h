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
#ifndef AGG_LCD_TEXT_INCLUDED
#define AGG_LCD_TEXT_INCLUDED

#include "agg_color_rgba.h"
#include "agg_path_storage.h"
#include "agg_trans_affine.h"

namespace agg
{
    // Result of render_lcd_text().
    //
    // lcd     - the path was rendered with RGB subpixel coverage.
    // gray    - no subpixel rendering was performed.  The RGB surface was
    //           either left untouched (opaque == false) or painted with the
    //           regular grayscale anti-aliasing pipeline (rotation/shear).
    // invalid - the arguments describe no usable destination surface.
    enum class LcdTextResult
    {
        lcd,
        gray,
        invalid
    };

    //--------------------------------------------------------------------
    // Render a vector path into an opaque 24-bit surface using three
    // horizontally ordered LED/LCD subpixel strips per device pixel.
    //
    // Device pixels are divided into three ordered strips; coverage is
    // rasterized on a 3x horizontal grid and then diffused across adjacent
    // strips with the [1 2 3 2 1]/9 filter.  Filtering is applied to the
    // whole scanline before the destination rectangle is clipped, so a
    // full-row render and a tiled redraw produce identical junction pixels.
    //
    // The rectangle is in device pixels, left-inclusive/right-exclusive:
    //     x in [x0, x1), y in [y0, y1)
    //
    // rgb/stride describe a 3-byte-per-pixel surface; stride is in bytes.
    // bgr selects B,G,R byte order instead of R,G,B.  opaque must be true
    // for subpixel rendering; with opaque == false nothing is written and
    // gray is returned so the caller can use the regular alpha pipeline.
    //
    // The path is supplied together with the actual device transform, so
    // the linear part of the matrix can be checked for rotation/shear.
    // Such transforms (and non-opaque destinations) fall back to AGG's
    // grayscale anti-aliasing; the caller recognizes this by the returned
    // LcdTextResult::gray.
    //--------------------------------------------------------------------
    LcdTextResult render_lcd_text(path_storage& path,
                                  const trans_affine& device_transform,
                                  unsigned char* rgb,
                                  int width, int height, int stride,
                                  int x0, int y0, int x1, int y1,
                                  bool bgr, bool opaque,
                                  rgba8 foreground);
}

#endif
