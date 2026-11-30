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
// LCD (sub-pixel) scanline rendering for known-opaque RGB surfaces.
//
// The device pixel is split horizontally into three ordered strips (the
// RGB or BGR sub-pixels of an LCD panel). Coverage is obtained on a grid
// with three times the horizontal resolution, filtered between adjacent
// strips with the [1,2,3,2,1]/9 kernel and only then clipped to the output
// rectangle, so that a full-surface render and any partial redraw produce
// identical colors on the shared boundary. Compositing runs on linear
// values obtained by decoding the standard sRGB channels and the result
// is encoded back to 8-bit sRGB.
//
// Transparent surfaces, compositing over an unknown background and paths
// whose device transform contains rotation or shear cannot use the
// sub-pixel route; the caller recognizes the fallback through the result
// code and keeps using the grayscale anti-aliasing pipeline.
//
//----------------------------------------------------------------------------
#ifndef AGG_LCD_TEXT_INCLUDED
#define AGG_LCD_TEXT_INCLUDED

#include "agg_basics.h"
#include "agg_path_storage.h"
#include "agg_trans_affine.h"
#include "agg_color_rgba.h"

namespace agg
{
    // Result of an LCD text rendering request.
    enum LcdTextResult
    {
        invalid = 0, // Bad arguments, nothing was rendered.
        gray    = 1, // Fell back to the grayscale AA pipeline.
        lcd     = 2  // Rendered with the sub-pixel LCD pipeline.
    };

    //-------------------------------------------------------------render_lcd_text
    // Rasterizes path transformed by mtx (the actual device transform) and
    // composites foreground into the 3-bytes-per-pixel RGB/BGR buffer.
    //
    // rgb     - pixel buffer, 3 bytes per pixel, tightly addressed with
    //           stride (in bytes); rows may carry padding through stride.
    // w,h     - buffer dimensions in device pixels.
    // x0,y0,x1,y1 - redraw rectangle in half-open device pixel coordinates.
    // bgr     - the panel orders its strips BGR instead of RGB; the edge
    //           strip coverages are exchanged, the green channel is kept.
    // opaque  - the surface is known opaque. When false, the buffer is not
    //           touched and gray is returned so that the caller can run its
    //           own grayscale compositing chain.
    // fg      - sRGB foreground color (rgba8); its alpha participates in
    //           the per-channel compositing.
    //
    // When the transform rotates or shears the path, the sub-pixel route
    // is unavailable: on an opaque surface the function renders through the
    // existing grayscale scanline pipeline itself and returns gray,
    // otherwise it returns gray without drawing. Bad arguments return
    // invalid.
    LcdTextResult render_lcd_text(const path_storage& path,
                                  const trans_affine& mtx,
                                  unsigned char* rgb,
                                  int width, int height, int stride,
                                  int x0, int y0, int x1, int y1,
                                  bool bgr, bool opaque,
                                  rgba8 foreground);
}

#endif
